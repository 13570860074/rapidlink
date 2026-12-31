#pragma once

namespace rapidlink
{
    /** 仅用于 C 导出入口。布尔值和 ID 都以 0 表示失败，异常不能跨过语言边界。
     * 可能留下登记或输出的操作须在内部完成回滚，再交给这里转换返回值。 */
    template <typename Action>
    inline auto sdkCall(Action action) noexcept -> decltype(action())
    {
        try
        {
            return action();
        }
        catch (...)
        {
            return decltype(action())();
        }
    }
} // namespace rapidlink
