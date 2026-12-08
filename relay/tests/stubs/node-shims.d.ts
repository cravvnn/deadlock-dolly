// The project type-checks against Workers types, not @types/node. These are
// the few Node built-ins the tests and Vitest config touch.
declare module "node:sqlite" {
  export class DatabaseSync {
    constructor(path: string);
    exec(sql: string): void;
    prepare(sql: string): {
      all(...params: unknown[]): Record<string, unknown>[];
      run(...params: unknown[]): unknown;
    };
    close(): void;
  }
}
