//===----------------------------------------------------------------------===//
// 中文聊天输入：IME 提交桥接 + 聊天编辑框 DBCS 光标/删除修正
//
// 目标二进制为 SoD Complete 3.2（入口点 0x21A884）。安装前校验关键函数
// 入口字节；不匹配的版本直接跳过，绝不把 Hook 写到别的函数上。
//===----------------------------------------------------------------------===//

#include "chatInput.h"

#include "H3FontExtensionInternal.h"
#include "chatInputCore.h"
#include "log.h"

#include <Windows.h>
#include <imm.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <functional>
#include <string>
#include <vector>

namespace H3FontExtension::chatInput
{
    namespace
    {
        // ============================================================
        // 目标版本地址（已用 IDB 与入口点共同核对）
        // ============================================================

        constexpr uintptr_t kTextEntrySetFocus = 0x5BAF00; // textEntryWidget::SetFocus(bool)
        constexpr uintptr_t kTextEntryOnKeyPress = 0x5BB000; // textEntryWidget::OnKeyPress(message&)
        constexpr uintptr_t kChatOnEnter = 0x554780;       // CChatEdit::OnEnter（用于识别聊天控件）
        constexpr uintptr_t kStringAssign = 0x404180;      // std::string::assign(const char*, uint32)
        constexpr uintptr_t kFontLineLength = 0x4B5580;    // font::LineLength(const char*, int)

        // ============================================================
        // 游戏对象布局（来自 3.2 IDB 的 textWidget/textEntryWidget）
        // ============================================================

        struct gameString
        {
            void* allocator;
            char* data;
            uint32_t length;
            uint32_t capacity;
        };

        struct gameWidget
        {
            void* vftable;
            void* parentWindow;
            void* prevWidget;
            void* nextWidget;
            int16_t id;
            int16_t priority;
            int16_t style;
            uint16_t status;
            int16_t x;
            int16_t y;
            int16_t width;
            int16_t height;
            void* rollOver;
            void* rightClick;
            bool freeText;
            uint8_t padding[3];
            int32_t sleepCount;
        };

        struct gameTextEntry : gameWidget
        {
            gameString text; // +0x30
            void* font;      // +0x40
            int32_t color;
            int32_t backColor;
            int32_t justify;
            void* textBack;
            void* saveBack;
            uint16_t cursorIndex;
            uint16_t bufferSize;
            int16_t textWidth;
            int16_t textHeight;
            int16_t textX;
            int16_t textY;
            int16_t textLines;
            int16_t attributes;
            int16_t type;
            int16_t displayOffset;
            int8_t cursorFlashOn;
            bool focus;
            bool autoDraw;
            uint8_t padding2;
        };

        struct gameWindowOrigin
        {
            void* vftable;
            int32_t priority;
            void* nextWindow;
            void* prevWindow;
            int32_t type;
            int32_t status;
            int32_t x;
            int32_t y;
            int32_t width;
            int32_t height;
        };

        struct gameMessage
        {
            int32_t command;
            int32_t subType;
            int32_t itemId;
            int32_t qualifier;
            int32_t mouseX;
            int32_t mouseY;
            int32_t extra;
            void* window;
        };

        static_assert(sizeof(gameWidget) == 0x30, "gameWidget layout mismatch");
        static_assert(offsetof(gameTextEntry, text) == 0x30, "text offset mismatch");
        static_assert(offsetof(gameTextEntry, font) == 0x40, "font offset mismatch");
        static_assert(offsetof(gameTextEntry, cursorIndex) == 0x58, "cursorIndex offset mismatch");
        static_assert(offsetof(gameTextEntry, bufferSize) == 0x5A, "bufferSize offset mismatch");
        static_assert(offsetof(gameTextEntry, textWidth) == 0x5C, "textWidth offset mismatch");
        static_assert(offsetof(gameTextEntry, textHeight) == 0x5E, "textHeight offset mismatch");
        static_assert(offsetof(gameTextEntry, textX) == 0x60, "textX offset mismatch");
        static_assert(offsetof(gameTextEntry, textY) == 0x62, "textY offset mismatch");
        static_assert(offsetof(gameTextEntry, textLines) == 0x64, "textLines offset mismatch");
        static_assert(offsetof(gameTextEntry, type) == 0x68, "type offset mismatch");
        static_assert(offsetof(gameTextEntry, focus) == 0x6D, "focus offset mismatch");
        static_assert(sizeof(gameTextEntry) == 0x70, "gameTextEntry layout mismatch");
        static_assert(offsetof(gameWindowOrigin, x) == 0x18, "window x offset mismatch");
        static_assert(offsetof(gameWindowOrigin, y) == 0x1C, "window y offset mismatch");
        static_assert(sizeof(gameMessage) == 0x20, "message layout mismatch");

        // ============================================================
        // 动态加载 IMM32（保持原插件的导入表与 Windows XP 兼容性）
        // ============================================================

        using immGetContextFn = HIMC(WINAPI*)(HWND);
        using immReleaseContextFn = BOOL(WINAPI*)(HWND, HIMC);
        using immGetCompositionStringWFn = LONG(WINAPI*)(HIMC, DWORD, LPVOID, DWORD);
        using immSetCompositionWindowFn = BOOL(WINAPI*)(HIMC, LPCOMPOSITIONFORM);
        using immSetCandidateWindowFn = BOOL(WINAPI*)(HIMC, LPCANDIDATEFORM);

        struct imeApi
        {
            immGetContextFn getContext = nullptr;
            immReleaseContextFn releaseContext = nullptr;
            immGetCompositionStringWFn getCompositionStringW = nullptr;
            immSetCompositionWindowFn setCompositionWindow = nullptr;
            immSetCandidateWindowFn setCandidateWindow = nullptr;
        };

        static imeApi gIme;
        static bool gImeLoadAttempted = false;

        /** @brief 动态载入 IMM32；缺失时聊天编辑仍可用，只是不接收 IME 文本 */
        bool loadImeApi()
        {
            if (gImeLoadAttempted)
                return gIme.getContext != nullptr;
            gImeLoadAttempted = true;

            const HMODULE imm = ::LoadLibraryW(L"imm32.dll");
            if (!imm)
                return false;

            gIme.getContext = reinterpret_cast<immGetContextFn>(
                ::GetProcAddress(imm, "ImmGetContext"));
            gIme.releaseContext = reinterpret_cast<immReleaseContextFn>(
                ::GetProcAddress(imm, "ImmReleaseContext"));
            gIme.getCompositionStringW = reinterpret_cast<immGetCompositionStringWFn>(
                ::GetProcAddress(imm, "ImmGetCompositionStringW"));
            gIme.setCompositionWindow = reinterpret_cast<immSetCompositionWindowFn>(
                ::GetProcAddress(imm, "ImmSetCompositionWindow"));
            gIme.setCandidateWindow = reinterpret_cast<immSetCandidateWindowFn>(
                ::GetProcAddress(imm, "ImmSetCandidateWindow"));

            return gIme.getContext && gIme.releaseContext && gIme.getCompositionStringW;
        }

        // ============================================================
        // 状态
        // ============================================================

        static bool gInputEnabled = false;
        static bool gHooksInstalled = false;
        static void* gActiveChat = nullptr;       ///< 当前持有焦点的 CChatEdit*
        static std::string gPendingCommit;        ///< 待写入编辑框的 DBCS 字节
        static bool gImeComposing = false;        ///< IME 正在组合

        static HWND gGameWindow = nullptr;
        static WNDPROC gOldWndProc = nullptr;
        static bool gGameWindowUnicode = false;

        constexpr UINT kImeCommitMessage = WM_APP + 0x51;

        // ============================================================
        // 版本入口校验（防止把 Hook 写到其它版本的不同函数上）
        // ============================================================

        template<std::size_t N>
        bool codeMatches(uintptr_t address, const uint8_t (&expected)[N])
        {
            if (::IsBadReadPtr(reinterpret_cast<const void*>(address), N))
                return false;
            return std::memcmp(reinterpret_cast<const void*>(address), expected, N) == 0;
        }

        bool isSupportedBinary()
        {
            static constexpr uint8_t kSetFocusPrologue[] = {
                0x55, 0x8B, 0xEC, 0x8A, 0x45, 0x08, 0x56, 0x8B, 0xF1, 0x88, 0x46, 0x6D
            };
            static constexpr uint8_t kOnKeyPressPrologue[] = {
                0x55, 0x8B, 0xEC, 0x81, 0xEC, 0x18, 0x07, 0x00, 0x00, 0x53, 0x8B, 0xD9,
                0x8A, 0x43, 0x6D
            };
            static constexpr uint8_t kChatOnEnterPrologue[] = {
                0x56, 0x8B, 0xF1, 0x8B, 0x46, 0x38, 0x85, 0xC0
            };
            static constexpr uint8_t kStringAssignPrologue[] = {
                0x55, 0x8B, 0xEC, 0x53, 0x56, 0x8B, 0x75, 0x0C, 0x8B, 0xD9, 0x83, 0xFE,
                0xFD, 0x76, 0x05
            };

            return codeMatches(kTextEntrySetFocus, kSetFocusPrologue)
                && codeMatches(kTextEntryOnKeyPress, kOnKeyPressPrologue)
                && codeMatches(kChatOnEnter, kChatOnEnterPrologue)
                && codeMatches(kStringAssign, kStringAssignPrologue);
        }

        // ============================================================
        // 游戏编辑控件访问
        // ============================================================

        using setFocusFn = void(__thiscall*)(void*, bool);
        using onKeyPressFn = int(__thiscall*)(void*, gameMessage*);
        using stringAssignFn = void(__thiscall*)(gameString*, const char*, uint32_t);
        using lineLengthFn = int(__thiscall*)(void*, const char*, int);

        /** @brief 是否为 CChatEdit 派生控件（有独立的 OnEnter 虚表槽） */
        bool isChatEntry(void* object)
        {
            if (!object || ::IsBadReadPtr(object, sizeof(gameTextEntry)))
                return false;

            const auto* entry = static_cast<const gameTextEntry*>(object);
            if (!entry->vftable || ::IsBadReadPtr(entry->vftable, 0x54))
                return false;

            const auto* vtable = static_cast<const uint8_t*>(entry->vftable);
            const uintptr_t onEnter = *reinterpret_cast<const uintptr_t*>(vtable + 0x50);
            return onEnter == kChatOnEnter;
        }

        bool isFocusedChat(void* object)
        {
            if (!isChatEntry(object))
                return false;
            return static_cast<const gameTextEntry*>(object)->focus;
        }

        void* activeChatIfFocused()
        {
            if (!gActiveChat)
                return nullptr;
            if (!isFocusedChat(gActiveChat))
            {
                gActiveChat = nullptr;
                gPendingCommit.clear();
                return nullptr;
            }
            return gActiveChat;
        }

        std::string getEntryText(const gameTextEntry* entry)
        {
            if (!entry->text.data || entry->text.length == 0)
                return {};
            return std::string(entry->text.data, entry->text.length);
        }

        void setEntryText(gameTextEntry* entry, const std::string& text)
        {
            const auto assign = reinterpret_cast<stringAssignFn>(kStringAssign);
            assign(&entry->text, text.c_str(), static_cast<uint32_t>(text.size()));
        }

        /**
         * @brief 以无副作用的按键消息刷新编辑框
         *
         * 走虚表 OnKeyPress，让 CChatEdit / CGameChatEdit 的重写链继续调用
         * UpdateScreen；codeX=0 在基类中不插入也不移动光标，只重建显示字符串。
         */
        void refreshTextEntry(void* object)
        {
            if (!object || ::IsBadReadPtr(object, sizeof(gameTextEntry)))
                return;

            const auto* entry = static_cast<const gameTextEntry*>(object);
            const auto* vtable = static_cast<const uint8_t*>(entry->vftable);
            const auto onKeyPress = *reinterpret_cast<const onKeyPressFn*>(vtable + 0x3C);
            if (!onKeyPress)
                return;

            gameMessage msg = {};
            msg.command = 1; // MESSAGE_KEY_DOWN
            msg.subType = 0; // 不产生字符、不移动光标
            onKeyPress(object, &msg);
        }

        void clearPendingInput()
        {
            gPendingCommit.clear();
            gImeComposing = false;
        }

        // ============================================================
        // IME 结果与候选窗位置
        // ============================================================

        /** @brief 读取当前 IME 组合结果（宽字符），转换后排队等待写入 */
        void collectImeResult(HWND hwnd)
        {
            if (!gIme.getContext || !gIme.releaseContext || !gIme.getCompositionStringW)
                return;

            const HIMC context = gIme.getContext(hwnd);
            if (!context)
                return;

            const LONG byteCount = gIme.getCompositionStringW(context, GCS_RESULTSTR, nullptr, 0);
            if (byteCount <= 0)
            {
                gIme.releaseContext(hwnd, context);
                return;
            }

            std::vector<wchar_t> buffer(static_cast<std::size_t>(byteCount) / sizeof(wchar_t) + 1, L'\0');
            const LONG copied = gIme.getCompositionStringW(context, GCS_RESULTSTR,
                buffer.data(), static_cast<DWORD>(buffer.size() * sizeof(wchar_t)));
            gIme.releaseContext(hwnd, context);
            if (copied <= 0)
                return;

            const std::size_t charCount = static_cast<std::size_t>(copied) / sizeof(wchar_t);
            const std::string encoded = convertCommitText(buffer.data(), charCount, gCodePage);
            if (encoded.empty())
                return;

            gPendingCommit += encoded;
            // 放到窗口消息队列里统一写入，避免在 IME 回调内部重入游戏绘制。
            ::PostMessageA(hwnd, kImeCommitMessage, 0, 0);
        }

        /** @brief 把输入法候选窗放到当前聊天框附近 */
        void positionImeWindows(HWND hwnd)
        {
            if (!gIme.getContext || !gIme.releaseContext)
                return;

            void* object = activeChatIfFocused();
            if (!object)
                return;

            const auto* entry = static_cast<const gameTextEntry*>(object);
            if (!entry->parentWindow || ::IsBadReadPtr(entry->parentWindow, sizeof(gameWindowOrigin)))
                return;

            const auto* parent = static_cast<const gameWindowOrigin*>(entry->parentWindow);
            POINT clientPoint = {
                parent->x + entry->textX,
                parent->y + entry->textY + entry->textHeight
            };

            const HIMC context = gIme.getContext(hwnd);
            if (!context)
                return;

            if (gIme.setCompositionWindow)
            {
                COMPOSITIONFORM form = {};
                form.dwStyle = CFS_POINT;
                form.ptCurrentPos = clientPoint; // 客户端坐标
                gIme.setCompositionWindow(context, &form);
            }
            if (gIme.setCandidateWindow)
            {
                POINT screenPoint = clientPoint;
                ::ClientToScreen(hwnd, &screenPoint);
                CANDIDATEFORM form = {};
                form.dwIndex = 0;
                form.dwStyle = CFS_CANDIDATEPOS;
                form.ptCurrentPos = screenPoint; // 屏幕坐标
                gIme.setCandidateWindow(context, &form);
            }
            gIme.releaseContext(hwnd, context);
        }

        // ============================================================
        // 提交文本：写入编辑框并刷新
        // ============================================================

        void commitPendingText()
        {
            std::string bytes;
            bytes.swap(gPendingCommit);

            void* object = activeChatIfFocused();
            if (!object || bytes.empty())
                return;

            auto* entry = static_cast<gameTextEntry*>(object);
            std::string text = getEntryText(entry);
            std::size_t cursor = entry->cursorIndex;

            const std::size_t maxLength = (entry->bufferSize > 0) ? entry->bufferSize - 1 : 0;
            const auto lineLength = reinterpret_cast<lineLengthFn>(kFontLineLength);
            const std::function<bool(const std::string&)> fits =
                [entry, lineLength](const std::string& candidate)
                {
                    if (entry->type == 3 || entry->textLines <= 0 || !entry->font)
                        return true;
                    return lineLength(entry->font, candidate.c_str(), entry->textWidth)
                        <= entry->textLines;
                };

            if (insertText(text, cursor, bytes, maxLength, fits))
            {
                setEntryText(entry, text);
                entry->cursorIndex = static_cast<uint16_t>(cursor);
                if (entry->displayOffset > static_cast<int16_t>(cursor))
                    entry->displayOffset = static_cast<int16_t>(cursor);
                refreshTextEntry(object);
            }
        }

        // ============================================================
        // textEntryWidget Hook
        // ============================================================

        void onFocusChanged(void* object, bool state)
        {
            if (state)
            {
                if (isChatEntry(object))
                {
                    gActiveChat = object;
                    clearPendingInput();
                }
                else if (gActiveChat == object)
                {
                    gActiveChat = nullptr;
                    clearPendingInput();
                }
            }
            else if (gActiveChat == object)
            {
                gActiveChat = nullptr;
                clearPendingInput();
            }
        }

        void __stdcall textEntrySetFocusHook(HiHook* hook, void* object, bool state)
        {
            const auto original = reinterpret_cast<setFocusFn>(hook->GetDefaultFunc());
            if (original)
                original(object, state);
            onFocusChanged(object, state);
        }

        /**
         * @brief 光标/退格/删除按 DBCS 整字处理
         *
         * 原版 OnKeyPress 只把光标移动/删除 1 个字节：在 "中"（D6 D0）后按
         * 退格会留下孤立首字节，产生乱码。这里先归一到字符边界，再整字删除；
         * 仅对聊天框且仅当涉及双字节字符（或光标已落在字符中间）时接管，
         * 其余按键仍走原版逻辑。
         */
        int handleDbcsEdit(void* object, gameMessage* msg, onKeyPressFn original)
        {
            // 只有方向/删除类按键才可能涉及 DBCS 边界；普通字符按键直接交还原版，
            // 避免每次击键都复制编辑框文本
            switch (msg->subType)
            {
            case 0x4B: // Left
            case 0x4D: // Right
            case 0x0E: // Backspace 扫描码
            case 0x7F: // 已转换的 KEYCODE_ASCII_DEL
            case 0x53: // Delete
                break;
            default:
                return original(object, msg);
            }

            auto* entry = static_cast<gameTextEntry*>(object);
            std::string text = getEntryText(entry);
            const editKeyResult edit = evaluateEditKey(text, entry->cursorIndex, msg->subType);
            if (!edit.handled)
                return original(object, msg);

            if (edit.erase)
            {
                text.erase(edit.eraseStart, edit.eraseCount);
                setEntryText(entry, text);
            }
            entry->cursorIndex = static_cast<uint16_t>(edit.cursor);
            if (entry->displayOffset > static_cast<int16_t>(edit.cursor))
                entry->displayOffset = static_cast<int16_t>(edit.cursor);

            // 用无字符消息刷新显示与父窗口通知；避免再次触发本 Hook。
            gameMessage refresh = {};
            refresh.command = 1;
            refresh.subType = 0;
            return original(object, &refresh);
        }

        int __stdcall textEntryOnKeyPressHook(HiHook* hook, void* object, gameMessage* msg)
        {
            const auto original = reinterpret_cast<onKeyPressFn>(hook->GetDefaultFunc());
            if (!original)
                return 0;

            if (isChatEntry(object))
            {
                const auto* entry = static_cast<const gameTextEntry*>(object);
                if (entry->focus)
                    return handleDbcsEdit(object, msg, original);
            }
            return original(object, msg);
        }

        // ============================================================
        // 游戏窗口子类：接收 IME 消息
        // ============================================================

        bool isImeControlKey(WPARAM key)
        {
            switch (key)
            {
            case VK_RETURN:
            case VK_ESCAPE:
            case VK_SPACE:
            case VK_BACK:
            case VK_TAB:
            case VK_LEFT:
            case VK_RIGHT:
            case VK_UP:
            case VK_DOWN:
            case VK_DELETE:
            case VK_HOME:
            case VK_END:
            case VK_PRIOR:
            case VK_NEXT:
                return true;
            default:
                return false;
            }
        }

        /**
         * @brief 处理窗口消息；返回 true 表示已消费
         */
        bool handleChatWindowMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
            LRESULT& result)
        {
            // 键消息占窗口消息的绝大多数：仅在需要时解析当前聊天控件，
            // 避免每条鼠标/定时器消息都走 IsBadReadPtr + 虚表读取
            if (msg == WM_KEYDOWN || msg == WM_KEYUP)
            {
                if (!activeChatIfFocused())
                    return false;
                if (wParam == VK_PROCESSKEY)
                {
                    result = 0;
                    return true;
                }
                if (msg == WM_KEYDOWN && gImeComposing && isImeControlKey(wParam))
                {
                    result = 0;
                    return true;
                }
                return false;
            }

            switch (msg)
            {
            case kImeCommitMessage:
                commitPendingText();
                result = 0;
                return true;

            case WM_IME_STARTCOMPOSITION:
                if (activeChatIfFocused())
                {
                    gImeComposing = true;
                    positionImeWindows(hwnd);
                    result = 0;
                    return true;
                }
                break;

            case WM_IME_COMPOSITION:
                if (activeChatIfFocused())
                {
                    if (lParam & GCS_RESULTSTR)
                        collectImeResult(hwnd);
                    if (lParam & (GCS_COMPSTR | GCS_COMPATTR | GCS_CURSORPOS))
                        gImeComposing = true;
                    positionImeWindows(hwnd);
                    if (lParam == 0)
                        gImeComposing = false;
                    result = 0;
                    return true;
                }
                break;

            case WM_IME_ENDCOMPOSITION:
                if (activeChatIfFocused())
                {
                    gImeComposing = false;
                    result = 0;
                    return true;
                }
                break;

            case WM_IME_CHAR:
                if (activeChatIfFocused())
                {
                    // 组合结果已由 WM_IME_COMPOSITION 直接读取，屏蔽默认
                    // DefWindowProc 再生成的 WM_IME_CHAR，避免重复或 '?'。
                    result = 0;
                    return true;
                }
                break;

            case WM_KILLFOCUS:
                gImeComposing = false;
                break;

            case WM_ACTIVATEAPP:
                if (!wParam)
                {
                    gImeComposing = false;
                    gPendingCommit.clear();
                }
                break;

            case WM_INPUTLANGCHANGE:
                gImeComposing = false;
                break;

            case WM_DESTROY:
                gActiveChat = nullptr;
                clearPendingInput();
                gGameWindow = nullptr;
                gOldWndProc = nullptr;
                break;

            default:
                break;
            }
            return false;
        }

        LRESULT CALLBACK chatWndProcA(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
        {
            LRESULT result = 0;
            if (handleChatWindowMessage(hwnd, msg, wParam, lParam, result))
                return result;
            return gOldWndProc
                ? ::CallWindowProcA(gOldWndProc, hwnd, msg, wParam, lParam)
                : ::DefWindowProcA(hwnd, msg, wParam, lParam);
        }

        LRESULT CALLBACK chatWndProcW(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
        {
            LRESULT result = 0;
            if (handleChatWindowMessage(hwnd, msg, wParam, lParam, result))
                return result;
            return gOldWndProc
                ? ::CallWindowProcW(gOldWndProc, hwnd, msg, wParam, lParam)
                : ::DefWindowProcW(hwnd, msg, wParam, lParam);
        }

        // ============================================================
        // 查找并挂接游戏窗口
        // ============================================================

        struct windowSearch
        {
            HWND preferred = nullptr;
            HWND fallback = nullptr;
        };

        BOOL CALLBACK findGameWindowProc(HWND hwnd, LPARAM param)
        {
            auto* search = reinterpret_cast<windowSearch*>(param);
            char className[64] = {};
            ::GetClassNameA(hwnd, className, static_cast<int>(sizeof(className)));
            if (::lstrcmpiA(className, "Heroes III") == 0)
            {
                search->preferred = hwnd;
                return FALSE;
            }

            if (!search->fallback && ::IsWindowVisible(hwnd) && ::GetWindow(hwnd, GW_OWNER) == nullptr)
                search->fallback = hwnd;
            return TRUE;
        }

        HWND findGameWindow()
        {
            windowSearch search;
            ::EnumThreadWindows(::GetCurrentThreadId(), findGameWindowProc,
                reinterpret_cast<LPARAM>(&search));
            return search.preferred ? search.preferred : search.fallback;
        }

        void detachGameWindow()
        {
            if (gGameWindow && gOldWndProc && ::IsWindow(gGameWindow))
            {
                if (gGameWindowUnicode)
                    ::SetWindowLongPtrW(gGameWindow, GWLP_WNDPROC,
                        reinterpret_cast<LONG_PTR>(gOldWndProc));
                else
                    ::SetWindowLongPtrA(gGameWindow, GWLP_WNDPROC,
                        reinterpret_cast<LONG_PTR>(gOldWndProc));
            }
            gGameWindow = nullptr;
            gOldWndProc = nullptr;
            gGameWindowUnicode = false;
            gActiveChat = nullptr;
            clearPendingInput();
        }
    } // namespace

    void initializeGameInput(PatcherInstance* instance, bool enabled)
    {
        gInputEnabled = enabled;
        if (!enabled)
        {
            logInfo("中文聊天输入：配置已关闭");
            return;
        }
        if (!instance)
            return;
        if (!isSupportedBinary())
        {
            logError("中文聊天输入：当前游戏版本与 3.2 聊天入口不匹配，已跳过（游戏保持原版聊天）");
            gInputEnabled = false;
            return;
        }
        if (!loadImeApi())
        {
            logError("中文聊天输入：无法加载 imm32.dll 的 IME 接口，已跳过");
            gInputEnabled = false;
            return;
        }

        // 包装 SetFocus / OnKeyPress：需要调用原函数，因此用 EXTENDED_。
        instance->WriteHiHook(kTextEntrySetFocus, SPLICE_, EXTENDED_, THISCALL_,
            textEntrySetFocusHook);
        instance->WriteHiHook(kTextEntryOnKeyPress, SPLICE_, EXTENDED_, THISCALL_,
            textEntryOnKeyPressHook);
        gHooksInstalled = true;
        logInfo("中文聊天输入：编辑 Hook 已安装（IME 提交 + DBCS 整字编辑）");
    }

    void attachToGameWindow()
    {
        if (!gInputEnabled || !gHooksInstalled)
            return;

        const HWND hwnd = findGameWindow();
        if (!hwnd)
            return;
        if (hwnd == gGameWindow && ::IsWindow(gGameWindow))
            return;

        detachGameWindow();
        loadImeApi();

        gGameWindow = hwnd;
        gGameWindowUnicode = ::IsWindowUnicode(hwnd) != FALSE;
        if (gGameWindowUnicode)
        {
            gOldWndProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(chatWndProcW)));
        }
        else
        {
            gOldWndProc = reinterpret_cast<WNDPROC>(::SetWindowLongPtrA(hwnd, GWLP_WNDPROC,
                reinterpret_cast<LONG_PTR>(chatWndProcA)));
        }

        if (!gOldWndProc)
        {
            logError("中文聊天输入：窗口子类化失败（HWND=0x%08X，错误 %u）",
                static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)), ::GetLastError());
            gGameWindow = nullptr;
            return;
        }

        logInfo("中文聊天输入：已挂接游戏窗口（HWND=0x%08X，%s窗口）",
            static_cast<unsigned>(reinterpret_cast<uintptr_t>(hwnd)),
            gGameWindowUnicode ? "Unicode" : "ANSI");
    }
}
