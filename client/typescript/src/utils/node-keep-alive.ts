/** Node 的连接引用和待回复请求共享一个保活句柄。浏览器无需保活。 */
let timer: ReturnType<typeof setInterval> | undefined;
let references = 0;

export class NodeKeepAlive {
    private m_active = false;

    set(active: boolean): void {
        if (active === this.m_active || typeof process === "undefined" || !process.versions?.node) {
            return;
        }
        this.m_active = active;
        if (active) {
            if (++references === 1) {
                timer = setInterval(() => {}, 0x7fffffff);
            }
        } else if (--references === 0) {
            clearInterval(timer);
            timer = undefined;
        }
    }
}
