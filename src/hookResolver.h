//===----------------------------------------------------------------------===//
// Hook 地址解析：硬编码地址校验 + 唯一签名扫描回退
//===----------------------------------------------------------------------===//

#pragma once

#include <cstdint>

namespace H3FontExtension
{
    /**
     * @brief 解析一个最合适的 Hook/代码位置地址
     *
     * 解析顺序：
     *   1. preferred 位于主模块内且入口字节与 signature 匹配 → 直接使用；
     *   2. 否则在主模块所有可执行节中扫描 signature，恰好命中一处 → 使用该地址；
     *   3. 未命中或多处命中 → 记录错误日志并返回 0（调用方应跳过相关 Hook）。
     *
     * signature 采用 IDA 风格的空格分隔字节串，例如 "55 8B EC 83 EC 18 8B 55 ?"；
     * 单个十六进制位可用 '?' 表示半字节通配（'?' / '??' 表示整字节通配）。
     *
     * @param name      用于日志的 Hook/函数名称
     * @param preferred 版本已知的硬编码地址（0 表示没有，可直接扫描）
     * @param signature 入口字节签名
     * @return 可用地址；失败返回 0
     */
    uintptr_t resolveBySignature(const char* name, uintptr_t preferred, const char* signature);
}
