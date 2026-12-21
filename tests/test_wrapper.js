import assert from 'node:assert/strict';
import Papagaio from '../dist/wasm/papagaio.js';

const papagaio = await new Papagaio().init();

try {
  papagaio.registerCommand('greet', (name, ...args) => `${name}:${args.join('|')}`);
  assert.equal(papagaio.process('$greet{hello}{world}'), 'greet:hello|world');

  papagaio.registerCommand('explode', () => {
    throw new Error('callback failed');
  });
  assert.throws(() => papagaio.process('$explode{}'), /callback failed/);

  papagaio.setArgs(['papagaio', 'input.pap', 'hello', 'name=João']);
  assert.equal(papagaio.process('$args$0|$args$1|$args$2|$name'), 'input.pap|hello|name=João|João');

  papagaio.setArgs(['papagaio', 'next.pap', 'updated']);
  assert.equal(papagaio.process('$args$0|$args$1'), 'next.pap|updated');
} finally {
  papagaio.destroy();
}

assert.throws(() => papagaio.process('after destroy'), /Papagaio not initialized/);
await papagaio.init();
assert.equal(papagaio.process('after init'), 'after init');
papagaio.destroy();
papagaio.destroy();

console.log('Wrapper regression tests passed.');
