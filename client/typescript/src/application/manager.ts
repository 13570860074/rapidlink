import type { Application } from "./application";

/** Manager 的初始化和销毁只由所属 Application 驱动。 */
export abstract class Manager {
    constructor(protected readonly m_application: Application) { }

    abstract init(): Promise<void>;
    abstract destroy(): void;
}
