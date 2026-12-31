/** 在同一个工作区汇总各架构产物，每个包只生成一个供所有运行器验收的归档。 */
import { mkdirSync, mkdtempSync, rmSync } from "node:fs";
import { resolve, join } from "node:path";
import { packAndCheck, requireTargets } from "./check-package.mjs";

requireTargets();
const root = process.cwd();
const build = resolve("build");
mkdirSync(build, { recursive: true });
const dir = mkdtempSync(join(build, "npm-candidate-"));
try {
    for (const role of ["envelope", "host", "client"]) {
        process.chdir(join(root, role, "typescript"));
        packAndCheck(dir);
    }
    console.log("Candidate packages in " + dir);
} catch (error) {
    rmSync(dir, { recursive: true, force: true });
    throw error;
} finally {
    process.chdir(root);
}
