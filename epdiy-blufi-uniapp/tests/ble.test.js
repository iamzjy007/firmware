const test = require('node:test')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const vm = require('node:vm')
const { createRequire } = require('node:module')
const Blufi = require('../blufi/blufi.js')
const { BleSession } = require('../blufi/session.js')
const C = require('../blufi/constants.js')

const tick = () => new Promise(resolve => setImmediate(resolve))
function fakeBle() {
  const api = { connectionListeners: new Set(), valueListeners: new Set(), calls: [], deferred: {}, storage: {} }
  api.onBLEConnectionStateChange = listener => api.connectionListeners.add(listener)
  api.offBLEConnectionStateChange = listener => api.connectionListeners.delete(listener)
  api.onBLECharacteristicValueChange = listener => api.valueListeners.add(listener)
  api.offBLECharacteristicValueChange = listener => api.valueListeners.delete(listener)
  const results = {
    createBLEConnection: {}, setBLEMTU: { mtu: 23 },
    getBLEDeviceServices: { services: [{ uuid: C.BLUFI_SERVICE_UUID }] },
    getBLEDeviceCharacteristics: { characteristics: [
      { uuid: C.BLUFI_WRITE_UUID, properties: { write: true } },
      { uuid: C.BLUFI_NOTIFY_UUID, properties: { notify: true } }
    ] }, notifyBLECharacteristicValueChange: {}, writeBLECharacteristicValue: {}, closeBLEConnection: {}
  }
  for (const method of Object.keys(results)) api[method] = args => {
    api.calls.push({ method, args })
    if (api.deferred[method]) api.deferred[method].push(args)
    else queueMicrotask(() => args.success && args.success(results[method]))
  }
  api.emitConnection = event => { for (const listener of api.connectionListeners) listener(event) }
  api.emitValue = event => { for (const listener of api.valueListeners) listener(event) }
  api.setStorageSync = (key, value) => { api.storage[key] = value }
  api.getStorageSync = key => api.storage[key] || ''
  api.hideLoading = api.showLoading = api.showToast = () => {}
  return api
}

function frame(type, payload, sequence = 0, control = 4) {
  return Uint8Array.from([type, control, sequence, payload.length, ...payload]).buffer
}

test('duplicate connect has one operation; ready follows successful notify registration', async () => {
  const api = fakeBle()
  api.deferred.notifyBLECharacteristicValueChange = []
  const session = new BleSession(api, new Blufi())
  const first = session.connect('A')
  assert.equal(first, session.connect('A'))
  await tick()
  assert.equal(session.ready, false)
  assert.equal(api.deferred.notifyBLECharacteristicValueChange.length, 1)
  api.deferred.notifyBLECharacteristicValueChange[0].success({})
  await first
  assert.equal(session.ready, true)
  assert.equal(api.calls.filter(call => call.method === 'createBLEConnection').length, 1)
  assert.equal(api.connectionListeners.size, 1)
  assert.equal(api.valueListeners.size, 1)
  session.dispose()
  assert.equal(api.connectionListeners.size, 0)
  assert.equal(api.valueListeners.size, 0)
})

test('device/service filtering, duplicate notifications and disconnection reset', async () => {
  const api = fakeBle()
  const protocol = new Blufi()
  const messages = []
  protocol.setCallback('onCustomData', text => messages.push(text))
  const session = new BleSession(api, protocol)
  await session.connect('B')
  const value = frame(C.BLUFI_BUILD_TYPE(C.BLUFI_TYPE.DATA, C.BLUFI_DATA_SUBTYPE.CUSTOM_DATA), protocol.stringToBytes('OK IP=192.168.1.2'))
  const event = { deviceId: 'B', serviceId: C.BLUFI_SERVICE_UUID, characteristicId: C.BLUFI_NOTIFY_UUID, value }
  api.emitValue({ ...event, deviceId: 'other' })
  api.emitValue({ ...event, serviceId: 'other' })
  api.emitConnection({ deviceId: 'other', connected: false })
  assert.equal(session.ready, true)
  assert.deepEqual(messages, [])
  api.emitValue(event)
  api.emitValue(event)
  assert.deepEqual(messages, ['OK IP=192.168.1.2'])
  api.emitConnection({ deviceId: 'B', connected: false })
  api.emitValue({ ...event, value: frame(0x4d, [1], 1) })
  assert.equal(session.ready, false)
  assert.equal(protocol.isConnected, false)
  assert.equal(messages.length, 1)
  session.dispose()
})

test('dispose cancels pending connection and late native success cannot revive it', async () => {
  const api = fakeBle()
  api.deferred.createBLEConnection = []
  const session = new BleSession(api, new Blufi())
  const result = assert.rejects(session.connect('C'), /cancelled/)
  session.dispose()
  await result
  api.deferred.createBLEConnection[0].success({})
  await tick()
  assert.equal(session.ready, false)
  assert.equal(api.calls.some(call => call.method === 'getBLEDeviceServices'), false)
  assert.ok(api.calls.filter(call => call.method === 'closeBLEConnection').length >= 1)
})

test('late success from disposed page does not close a replacement page connection', async () => {
  const api = fakeBle()
  api.deferred.createBLEConnection = []
  const old = new BleSession(api, new Blufi())
  const rejected = assert.rejects(old.connect('replacement'), /cancelled/)
  old.dispose()
  await rejected
  const current = new BleSession(api, new Blufi())
  const connected = current.connect('replacement')
  const closeCount = api.calls.filter(call => call.method === 'closeBLEConnection').length
  api.deferred.createBLEConnection[0].success({})
  assert.equal(api.calls.filter(call => call.method === 'closeBLEConnection').length, closeCount)
  api.deferred.createBLEConnection[1].success({})
  await connected
  assert.equal(current.ready, true)
  current.dispose()
})

test('provisioning is deduplicated, UTF-8 and fragmented to MTU 23 with serial writes', async () => {
  const api = fakeBle()
  const protocol = new Blufi()
  const session = new BleSession(api, protocol)
  await session.connect('D')
  const first = session.provision('中文网络 带空格', 'password-with-more-than-sixteen-bytes')
  assert.equal(first, session.provision('ignored', 'ignored'))
  await first
  const writes = api.calls.filter(call => call.method === 'writeBLECharacteristicValue')
    .map(call => new Uint8Array(call.args.value))
  assert.ok(writes.length > 4)
  assert.ok(writes.every(packet => packet.length <= 20))
  assert.deepEqual(writes.map(packet => packet[2]), writes.map((packet, i) => i))
  const received = []
  const peer = new Blufi()
  peer.handleCtrlFrame = (subtype, payload) => received.push({ subtype, payload: Array.from(payload) })
  peer.handleDataFrame = (subtype, payload) => received.push({ subtype, payload: Array.from(payload) })
  writes.forEach(packet => peer.handleNotification(packet.buffer))
  assert.equal(received.length, 4)
  assert.equal(protocol.bytesToString(received[1].payload), '中文网络 带空格')
  assert.equal(protocol.bytesToString(received[2].payload), 'password-with-more-than-sixteen-bytes')
  assert.equal(received[3].subtype, C.BLUFI_CTRL_SUBTYPE.CONN_TO_AP)
  session.dispose()
})

test('disconnect cancels an in-flight write and the remaining credential commands', async () => {
  const api = fakeBle()
  const session = new BleSession(api, new Blufi())
  await session.connect('E')
  api.deferred.writeBLECharacteristicValue = []
  const rejected = assert.rejects(session.provision('ssid', 'password'), /cancelled/)
  await tick()
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  api.emitConnection({ deviceId: 'E', connected: false })
  await rejected
  api.deferred.writeBLECharacteristicValue[0].success({})
  await tick()
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  assert.equal(session.provisioning, null)
  session.dispose()
})

test('write callback timeout closes the uncertain connection and prevents later sends', async () => {
  const api = fakeBle()
  const session = new BleSession(api, new Blufi(), {}, 15)
  await session.connect('F')
  api.deferred.writeBLECharacteristicValue = []
  await assert.rejects(session.provision('ssid', 'password'), /timed out/)
  assert.equal(session.ready, false)
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  api.deferred.writeBLECharacteristicValue[0].success({})
  await tick()
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  session.dispose()
})

test('failed credential write stops the batch and validates SSID byte limits', async () => {
  const api = fakeBle()
  const session = new BleSession(api, new Blufi())
  await session.connect('G')
  await assert.rejects(session.provision('中'.repeat(11), ''), /length/)
  api.deferred.writeBLECharacteristicValue = []
  const rejected = assert.rejects(session.provision('ssid', 'password'), /failed/)
  await tick()
  api.deferred.writeBLECharacteristicValue[0].fail({ errCode: 10008 })
  await rejected
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  assert.equal(session.ready, false)
  session.dispose()
})

test('queued commands wait for each native write completion', async () => {
  const api = fakeBle()
  const protocol = new Blufi()
  const session = new BleSession(api, protocol)
  await session.connect('serial')
  api.deferred.writeBLECharacteristicValue = []
  const first = session.send(() => protocol.getBlufiBuildPacketGetVersion())
  const second = session.send(() => protocol.getBlufiBuildPacketGetWiFiStatus())
  await tick()
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 1)
  api.deferred.writeBLECharacteristicValue[0].success({})
  await first
  await tick()
  assert.equal(api.deferred.writeBLECharacteristicValue.length, 2)
  api.deferred.writeBLECharacteristicValue[1].success({})
  await second
  const packets = api.deferred.writeBLECharacteristicValue.map(args => new Uint8Array(args.value))
  assert.deepEqual(packets.map(packet => packet[2]), [0, 1])
  session.dispose()
})

test('official esp_crc16_be-compatible checksum is accepted', () => {
  const protocol = new Blufi()
  const messages = []
  protocol.setCallback('onCustomData', text => messages.push(text))
  // CRC of [sequence=0, length=1, payload=0x41] with initial/final complement.
  protocol.handleNotification(Uint8Array.of(0x4d, 0x06, 0, 1, 0x41, 0xb7, 0x58).buffer)
  assert.deepEqual(messages, ['A'])
})

test('an unsupported negotiation packet is never treated as completed security', async () => {
  const protocol = new Blufi()
  let completed = false
  protocol.setCallback('onNegotiationComplete', () => { completed = true })
  protocol.handleNegotiationResponse(Uint8Array.of(0, 1, 7))
  assert.equal(protocol.isNegotiated, false)
  assert.equal(completed, false)
  assert.equal(await protocol.sendNegotiation(), false)
  assert.throws(() => protocol.getBlufiBuildPacketGetNegotitionData(), /does not implement/)
})

test('fragmented reports and custom IP responses parse the full payload once', () => {
  const sender = new Blufi()
  const receiver = new Blufi()
  const reports = [], custom = []
  receiver.setCallback('onWifiStatusChanged', report => reports.push(report))
  receiver.setCallback('onCustomData', text => custom.push(text))
  const ssid = sender.stringToBytes('保留 SSID 空格 ')
  const report = sender.buildPacket(C.BLUFI_TYPE.DATA, C.BLUFI_DATA_SUBTYPE.WIFI_REP,
    Uint8Array.from([1, 0, 0, C.BLUFI_DATA_SUBTYPE.STA_SSID, ssid.length, ...ssid]))
  sender.fragmentPacket(report, 20).forEach(packet => receiver.handleNotification(packet))
  assert.equal(reports.length, 1)
  assert.equal(reports[0].staSsid, '保留 SSID 空格 ')
  const text = 'OK IP=192.168.123.124'
  sender.fragmentPacket(sender.buildPacket(C.BLUFI_TYPE.DATA, C.BLUFI_DATA_SUBTYPE.CUSTOM_DATA,
    sender.stringToBytes(text)), 20).forEach(packet => receiver.handleNotification(packet))
  assert.deepEqual(custom, [text])
})

test('truncated, corrupt, encrypted, mixed and oversized fragments never dispatch', () => {
  const protocol = new Blufi()
  const messages = [], errors = []
  protocol.setCallback('onCustomData', text => messages.push(text))
  protocol.setCallback('onError', error => errors.push(error))
  protocol.handleNotification(Uint8Array.of(0x4d, 0, 0).buffer)
  protocol.handleNotification(Uint8Array.of(0x4d, 0, 0, 3, 65).buffer)
  protocol.handleNotification(frame(0x4d, [65], 0, 1))
  protocol.handleNotification(Uint8Array.of(0x4d, 2, 0, 1, 65, 0, 0).buffer)
  protocol.handleNotification(frame(0x4d, [0xff, 0xff, 65], 0, 0x10))
  assert.deepEqual(messages, [])
  assert.equal(errors.length, 5)
  protocol.resetState()
  protocol.handleNotification(frame(0x4d, [4, 0, 65], 0, 0x10))
  protocol.handleNotification(frame(0x45, [66, 67, 68], 1))
  assert.deepEqual(messages, [])
  assert.equal(errors.length, 6)
})

function loadPage(relative, api, clock = {}) {
  const filename = path.join(__dirname, '..', relative)
  const source = fs.readFileSync(filename, 'utf8').match(/<script>([\s\S]*?)<\/script>/)[1]
    .replace('export default', 'module.exports =')
  const context = { module: { exports: {} }, require: createRequire(filename), uni: api,
    setTimeout, clearTimeout, setInterval, clearInterval, ...clock }
  vm.runInNewContext(source, context, { filename })
  const definition = context.module.exports
  const page = definition.data()
  for (const [name, method] of Object.entries(definition.methods || {})) page[name] = method.bind(page)
  for (const [name, getter] of Object.entries(definition.computed || {})) {
    Object.defineProperty(page, name, { get: getter.bind(page) })
  }
  return { page, definition }
}

test('production device page cancels pairing on exit and ignores late token responses', async () => {
  const api = fakeBle()
  let request
  api.request = options => {
    request = options
    return { abort() {} }
  }
  const { page } = loadPage('pages/device/device.vue', api)
  Object.assign(page, { _active: true, _pageEpoch: 1, _timers: new Set(), _scanGeneration: 0,
    deviceId: 'H', deviceIp: '192.168.1.2' })
  const pending = page.pairDevice(page.deviceIp)
  page.releaseSession()
  request.success({ statusCode: 200, data: { token: 'test-token-must-not-be-saved' } })
  assert.equal(await pending, false)
  assert.equal(api.storage.epdiy_device_auth, undefined)
  assert.equal(api.storage.epdiy_device_token, undefined)
})

test('production scanner registers one listener and continuous advertisements do not starve auto-connect', () => {
  const listeners = new Set(), timers = new Map()
  let nextTimer = 0, navigation = 0
  const api = fakeBle()
  api.onBluetoothDeviceFound = listener => listeners.add(listener)
  api.offBluetoothDeviceFound = listener => listeners.delete(listener)
  api.stopBluetoothDevicesDiscovery = api.closeBluetoothAdapter = () => {}
  api.navigateTo = () => { navigation++ }
  const { page, definition } = loadPage('pages/index/index.vue', api, {
    setTimeout: callback => { const id = ++nextTimer; timers.set(id, callback); return id },
    clearTimeout: id => timers.delete(id)
  })
  definition.onLoad.call(page)
  page._active = true
  page.searching = true
  page.onBluetoothDeviceFound()
  page.onBluetoothDeviceFound()
  assert.equal(listeners.size, 1)
  for (let i = 0; i < 20; ++i) for (const listener of listeners) {
    listener({ devices: [{ deviceId: 'I', name: 'BLUFI_AABBCCDDEEFF', RSSI: -40 }] })
  }
  assert.equal(nextTimer, 1)
  const callback = timers.values().next().value
  callback()
  assert.equal(navigation, 1)
  definition.onUnload.call(page)
  assert.equal(listeners.size, 0)
})

test('books page never sends a different device credential', () => {
  const api = fakeBle()
  api.storage.epdiy_device_auth = { deviceId: 'old', ip: '192.168.1.1', token: 'old-token' }
  api.request = options => { options.fail({ errMsg: 'offline' }); return { abort() {} } }
  const { page, definition } = loadPage('pages/books/books.vue', api)
  definition.onLoad.call(page, { deviceId: 'new', ip: '192.168.1.2' })
  assert.equal(page.token, '')
})
