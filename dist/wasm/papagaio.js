import ModuleFactory from './papagaio_wasm.js';

class Papagaio {
  constructor() {
    this._module = null;
    this._ctx = null;
    this._initialized = false;
    this._args = [];
    this._argPointers = [];
    this._commandPointers = [];
    this._callbackError = null;
  }

  async init() {
    if (this._initialized) return this;
    
    // Load WASM module
    this._module = await ModuleFactory();
    this._ctx = this._module._papagaio_open();
    this._initialized = true;
    return this;
  }

  registerCommand(name, handler) {
    if (!this._initialized || !this._ctx) throw new Error("Papagaio not initialized. Call init() first.");
    if (typeof name !== 'string' || name.length === 0) throw new TypeError('Command name must be a non-empty string.');
    if (typeof handler !== 'function') throw new TypeError('Command handler must be a function.');

    const callback = (ctx, namePtr, argc, argvPtr, arglPtr) => {
      try {
        const commandName = this._module.UTF8ToString(namePtr);
        const args = [];
        for (let i = 0; i < argc; i++) {
          const argPtr = this._module.getValue(argvPtr + (i * 4), 'i32');
          const argLen = this._module.getValue(arglPtr + (i * 4), 'i32') >>> 0;
          args.push(this._module.UTF8ToString(argPtr, argLen));
        }
        const result = handler(commandName, ...args);
        const output = result == null ? '' : String(result);
        const outputLen = this._module.lengthBytesUTF8(output) + 1;
        const outputPtr = this._module._malloc(outputLen);
        if (!outputPtr) throw new Error('Unable to allocate command output.');
        this._module.stringToUTF8(output, outputPtr, outputLen);
        return outputPtr;
      } catch (error) {
        this._callbackError = error;
        return 0;
      }
    };

    const callbackPtr = this._module.addFunction(callback, 'iiiiiii');
    const nameLen = this._module.lengthBytesUTF8(name) + 1;
    const namePtr = this._module._malloc(nameLen);
    if (!namePtr) {
      this._module.removeFunction(callbackPtr);
      throw new Error('Unable to allocate command name.');
    }
    let registerResult;
    try {
      this._module.stringToUTF8(name, namePtr, nameLen);
      registerResult = this._module._papagaio_register_command(this._ctx, namePtr, callbackPtr, 0);
    } finally {
      this._module._free(namePtr);
    }
    if (registerResult !== 0) {
      this._module.removeFunction(callbackPtr);
      throw new Error(`Unable to register command: ${name}`);
    }
    this._commandPointers.push(callbackPtr);
  }

  setArgs(argv) {
    if (!this._initialized || !this._ctx) throw new Error("Papagaio not initialized. Call init() first.");
    if (!Array.isArray(argv)) throw new TypeError('Arguments must be an array.');
    const values = argv.map(String);

    const argc = values.length;
    const argvPtr = this._module._malloc(Math.max(argc * 4, 4));
    if (!argvPtr) throw new Error('Unable to allocate argument vector.');
    const argPointers = [argvPtr];
    try {
      for (let i = 0; i < argc; i++) {
        const str = values[i];
        const strLen = this._module.lengthBytesUTF8(str) + 1;
        const strPtr = this._module._malloc(strLen);
        if (!strPtr) throw new Error('Unable to allocate argument string.');
        argPointers.push(strPtr);
        this._module.stringToUTF8(str, strPtr, strLen);
        this._module.setValue(argvPtr + (i * 4), strPtr, 'i32');
      }
      this._module._papagaio_set_args(this._ctx, argc, argvPtr);
    } catch (error) {
      for (const ptr of argPointers) this._module._free(ptr);
      throw error;
    }

    for (const ptr of this._argPointers) this._module._free(ptr);
    this._argPointers = argPointers;
    this._args = values;
  }

  process(text) {
    if (!this._initialized || !this._ctx) throw new Error("Papagaio not initialized. Call init() first.");

    const textLen = this._module.lengthBytesUTF8(text);
    const textPtr = this._module._malloc(textLen + 1);
    if (!textPtr) throw new Error('Unable to allocate input text.');

    let outPtr = 0;
    try {
      this._module.stringToUTF8(text, textPtr, textLen + 1);
      this._callbackError = null;
      outPtr = this._module._papagaio_process_text(this._ctx, textPtr, textLen);
      if (this._callbackError) throw this._callbackError;
      if (!outPtr) {
        let message = 'Papagaio processing failed.';
        if (typeof this._module._papagaio_last_error === 'function') {
          const errPtr = this._module._papagaio_last_error(this._ctx);
          if (errPtr) message = this._module.UTF8ToString(errPtr);
        }
        throw new Error(message);
      }
      return this._module.UTF8ToString(outPtr);
    } finally {
      this._module._free(textPtr);
      if (outPtr) this._module._free(outPtr);
    }
  }

  destroy() {
    if (this._ctx) {
      this._module._papagaio_close(this._ctx);
      this._ctx = null;
    }
    for (const ptr of this._argPointers) this._module?._free(ptr);
    this._argPointers = [];
    for (const ptr of this._commandPointers) this._module?.removeFunction(ptr);
    this._commandPointers = [];
    this._args = [];
    this._callbackError = null;
    this._initialized = false;
    this._module = null;
  }
}

export default Papagaio;
