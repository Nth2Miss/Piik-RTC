import { test } from 'node:test';
import assert from 'node:assert/strict';
import { createApp } from '../app.js';
import { RoomStore } from '../rooms/store.js';

const credentials = { AGORA_APP_ID: 'a'.repeat(32), AGORA_APP_CERTIFICATE: 'b'.repeat(32) };
async function server(t, minimum) {
  const store = new RoomStore();
  const app = createApp({ ...credentials, MIN_DESKTOP_VERSION: minimum }, store);
  const instance = app.listen(0, '127.0.0.1');
  await new Promise(resolve => instance.once('listening', resolve));
  t.after(async () => { await new Promise(resolve => instance.close(resolve)); app.locals.close(); });
  const base = `http://127.0.0.1:${instance.address().port}`;
  const browser = name => {
    let cookie = '';
    let registered = false;
    const request = async (route, body, method, headers = {}) => {
      const response = await fetch(base + route, { method: method || (body === undefined ? 'GET' : 'POST'),
        headers: { 'Content-Type': 'application/json', Cookie: cookie, ...headers }, body: body === undefined ? undefined : JSON.stringify(body) });
      cookie = response.headers.get('set-cookie')?.split(';')[0] || cookie;
      return { status: response.status, data: await response.json() };
    };
    return async (...args) => {
      if (name && !registered) { await request('/api/profile', { name }); registered = true; }
      return request(...args);
    };
  };
  return { owner: browser('房主'), guest: browser('朋友'), store };
}

test('新版桌面建房后旧网页可进入，历史房间的版本字段不再生效', async t => {
  const { owner, guest, store } = await server(t, '2.0.3');
  const created = await owner('/api/rooms', { name: '桌面房间' }, 'POST', { 'X-Client-Version': '2.0.3', 'X-Desktop-Version': '2.0.3' });
  assert.equal(created.status, 201);
  const { id } = created.data;
  assert.equal(store.get(id).minVersion, null);
  store.db.prepare('UPDATE rooms SET minVersion = ? WHERE id = ?').run('2.0.3', id);
  const web = { 'X-Client-Version': '2.0.2' };
  const listed = await guest('/api/rooms', undefined, 'GET', web);
  assert.equal(listed.data.rooms[0].joinable, true);
  assert.equal(listed.data.rooms[0].minVersion, null);
  assert.equal((await guest(`/api/rooms/${id}/token`, {}, 'POST', web)).status, 200);
});

test('网页创建的房间也按服务端下限检查桌面版本，忽略页面版本', async t => {
  const { owner, guest } = await server(t, '2.0.10');
  const created = await owner('/api/rooms', { name: '网页房间' });
  const route = `/api/rooms/${created.data.id}`;
  for (const version of ['2.0.9', 'invalid', '']) {
    const headers = { 'X-Desktop-Version': version, 'X-Client-Version': '3.0.0' };
    const listed = await guest('/api/rooms', undefined, 'GET', headers);
    assert.equal(listed.data.rooms[0].joinable, false);
    const detail = await guest(route, undefined, 'GET', headers);
    assert.equal(detail.data.joinable, false);
    assert.equal(detail.data.minVersion, '2.0.10');
    const denied = await guest(`${route}/token`, {}, 'POST', headers);
    assert.equal(denied.status, 403);
    assert.equal(denied.data.minVersion, '2.0.10');
  }
  const allowed = await guest(`${route}/token`, {}, 'POST', { 'X-Client-Version': '2.0.2', 'X-Desktop-Version': '2.0.10' });
  assert.equal(allowed.status, 200);
});

test('未设置下限时旧桌面端可加入新版桌面端创建的房间', async t => {
  const { owner, guest } = await server(t);
  const created = await owner('/api/rooms', { name: '不限版本' }, 'POST', { 'X-Desktop-Version': '2.0.3' });
  assert.equal(created.data.minVersion, null);
  const joined = await guest(`/api/rooms/${created.data.id}/token`, {}, 'POST', { 'X-Desktop-Version': '2.0.2' });
  assert.equal(joined.status, 200);
});

test('错误的最低版本配置在启动时提示', () => {
  assert.throws(() => createApp({ MIN_DESKTOP_VERSION: '2.x' }, null), /MIN_DESKTOP_VERSION/);
});
