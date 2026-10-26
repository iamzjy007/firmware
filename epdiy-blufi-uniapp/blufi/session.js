const Constants = require('./constants.js')
// Late native callbacks must not close a replacement page's connection.
const owners = new Map()

function cancelled() { return new Error('BLE session cancelled') }
function sameUuid(a, b) {
  const normalize = value => {
    const text = String(value || '').toUpperCase()
    return text.length === 4 ? '0000' + text + '-0000-1000-8000-00805F9B34FB' : text
  }
  return normalize(a) === normalize(b)
}

/** Own one BLE connection, its listeners and all outstanding async operations. */
class BleSession {
  constructor(api, protocol, callbacks = {}, timeoutMs = 8000) {
    this.api = api
    this.protocol = protocol
    this.callbacks = callbacks
    this.timeoutMs = timeoutMs
    this.epoch = 0
    this.pending = new Set()
    this.tail = Promise.resolve()
    this.ready = false
    this.connecting = false
    this.disposed = false
    this.maxWrite = 20 // ATT MTU 23 until negotiation actually succeeds.
    this._connectionListener = event => {
      if (this.disposed || event.deviceId !== this.deviceId || event.connected) return
      const wasActive = this.ready || this.connecting
      this._reset()
      if (owners.get(this.deviceId) === this._owner) owners.delete(this.deviceId)
      if (wasActive && this.callbacks.onDisconnected) this.callbacks.onDisconnected()
    }
    this._valueListener = event => {
      if (this.disposed || !this.ready || event.deviceId !== this.deviceId ||
          !sameUuid(event.characteristicId, this.notifyId) ||
          (event.serviceId && !sameUuid(event.serviceId, this.serviceId))) return
      this.protocol.handleNotification(event.value)
    }
    this.protocol.setCallback('onAckRequired', sequence => {
      if (!this.ready) return
      this.send(() => this.protocol.buildPacket(Constants.BLUFI_TYPE.CTRL, Constants.BLUFI_CTRL_SUBTYPE.ACK, Uint8Array.of(sequence))).catch(() => {})
    })
    api.onBLEConnectionStateChange(this._connectionListener)
    api.onBLECharacteristicValueChange(this._valueListener)
  }

  _state() {
    if (this.callbacks.onState) this.callbacks.onState({ ready: this.ready, connecting: this.connecting })
  }

  _reset() {
    this.epoch++
    this.ready = false
    this.connecting = false
    this.connection = null
    this.provisioning = null
    this.maxWrite = 20
    this.credentialsSent = false
    for (const reject of Array.from(this.pending)) reject(cancelled())
    this.pending.clear()
    this.tail = Promise.resolve()
    this.protocol.onBlufiConnectionStateChange(false)
    this._state()
  }

  _call(method, args, epoch, timeout = this.timeoutMs) {
    return new Promise((resolve, reject) => {
      if (this.disposed || epoch !== this.epoch) return reject(cancelled())
      let settled = false
      const finish = (error, result) => {
        if (settled) return
        settled = true
        clearTimeout(timer)
        this.pending.delete(cancel)
        if (error) reject(error)
        else if (this.disposed || epoch !== this.epoch) reject(cancelled())
        else resolve(result || {})
      }
      const cancel = error => finish(error)
      const timer = setTimeout(() => finish(new Error(method + ' timed out')), timeout)
      this.pending.add(cancel)
      try {
        this.api[method]({ ...args, success: result => {
          if ((settled || this.disposed || epoch !== this.epoch) && method === 'createBLEConnection' && !owners.has(args.deviceId)) {
            this.api.closeBLEConnection({ deviceId: args.deviceId, fail: () => {} })
          }
          finish(null, result)
        },
          fail: error => finish(new Error(method + ' failed (' + (error.errCode || 'unknown') + ')')) })
      } catch (error) { finish(error) }
    })
  }

  connect(deviceId) {
    if (this.disposed || !deviceId) return Promise.reject(cancelled())
    if (this.connection && deviceId === this.deviceId) return this.connection
    if (this.ready && deviceId === this.deviceId) return Promise.resolve()
    if (this.deviceId && this.deviceId !== deviceId) this.disconnect()
    this._reset()
    this.deviceId = deviceId
    this._owner = {}
    owners.set(deviceId, this._owner)
    this.connecting = true
    this._state()
    const epoch = this.epoch
    const operation = this._connect(epoch).catch(error => {
      if (epoch === this.epoch) this.disconnect()
      throw error
    }).finally(() => {
      if (epoch === this.epoch) this.connection = null
    })
    this.connection = operation
    return operation
  }

  async _connect(epoch) {
    await this._call('createBLEConnection', { deviceId: this.deviceId, timeout: this.timeoutMs }, epoch)
    // MTU is optional; never assume 240 just because it was requested.
    if (this.api.setBLEMTU) {
      try {
        const result = await this._call('setBLEMTU', { deviceId: this.deviceId, mtu: 240 }, epoch, 1500)
        if (Number(result.mtu) >= 23) this.maxWrite = Math.min(259, Number(result.mtu) - 3)
      } catch (error) {
        if (epoch !== this.epoch || this.disposed) throw error
      }
    }
    const services = await this._call('getBLEDeviceServices', { deviceId: this.deviceId }, epoch)
    const service = (services.services || []).find(item => sameUuid(item.uuid, Constants.BLUFI_SERVICE_UUID))
    if (!service) throw new Error('BluFi service missing')
    this.serviceId = service.uuid
    const result = await this._call('getBLEDeviceCharacteristics',
      { deviceId: this.deviceId, serviceId: this.serviceId }, epoch)
    const write = (result.characteristics || []).find(item => sameUuid(item.uuid, Constants.BLUFI_WRITE_UUID) &&
      item.properties && (item.properties.write || item.properties.writeNoResponse))
    const notify = (result.characteristics || []).find(item => sameUuid(item.uuid, Constants.BLUFI_NOTIFY_UUID) &&
      item.properties && (item.properties.notify || item.properties.indicate))
    if (!write || !notify) throw new Error('BluFi characteristics missing')
    this.writeId = write.uuid
    this.writeType = write.properties.write ? 'write' : 'writeNoResponse'
    this.notifyId = notify.uuid
    await this._call('notifyBLECharacteristicValueChange', { state: true, deviceId: this.deviceId,
      serviceId: this.serviceId, characteristicId: this.notifyId }, epoch)
    if (epoch !== this.epoch || this.disposed) throw cancelled()
    this.ready = true
    this.connecting = false
    this.protocol.onBlufiConnectionStateChange(true)
    this._state()
  }

  send(buildPacket) {
    const epoch = this.epoch
    const operation = this.tail.then(async () => {
      if (this.disposed || !this.ready || epoch !== this.epoch) throw cancelled()
      const packet = typeof buildPacket === 'function' ? buildPacket() : buildPacket
      const frames = this.protocol.fragmentPacket(packet, this.maxWrite)
      for (const frame of frames) {
        if (epoch !== this.epoch) throw cancelled()
        await this._call('writeBLECharacteristicValue', { deviceId: this.deviceId,
          serviceId: this.serviceId, characteristicId: this.writeId, writeType: this.writeType, value: frame }, epoch)
      }
    })
    this.tail = operation.catch(() => {})
    return operation.catch(error => {
      // A write may have reached the peer even when its callback times out.
      // Reusing its sequence/partially written credentials is unsafe.
      if (epoch === this.epoch) this.disconnect()
      throw error
    })
  }

  provision(ssid, password) {
    if (this.provisioning) return this.provisioning
    const ssidLength = this.protocol.stringToBytes(ssid).length
    const passwordLength = this.protocol.stringToBytes(password).length
    if (!ssidLength || ssidLength > 32 || passwordLength > 64) {
      return Promise.reject(new Error('SSID/password byte length is invalid'))
    }
    const epoch = this.epoch
    const operation = (async () => {
      const builders = [
        () => this.protocol.getBlufiBuildPacketSetOpModeSTA(),
        () => this.protocol.getBlufiBuildPacketSetSSID(ssid),
        () => this.protocol.getBlufiBuildPacketSetPassword(password),
        () => this.protocol.getBlufiBuildPacketSetConnectAP()
      ]
      this.credentialsSent = false
      for (let index = 0; index < builders.length; ++index) {
        const build = builders[index]
        if (index === builders.length - 1) this.credentialsSent = true
        if (epoch !== this.epoch || !this.ready) throw cancelled()
        await this.send(build)
      }
    })().finally(() => {
      if (epoch === this.epoch) this.provisioning = null
    })
    this.provisioning = operation
    return operation
  }

  disconnect() {
    const deviceId = this.deviceId
    const wasActive = this.ready || this.connecting
    this._reset()
    if (deviceId && owners.get(deviceId) === this._owner) {
      owners.delete(deviceId)
      this.api.closeBLEConnection({ deviceId, fail: () => {} })
    }
    if (wasActive && this.callbacks.onDisconnected) this.callbacks.onDisconnected()
  }

  dispose() {
    if (this.disposed) return
    this.disposed = true
    this.disconnect()
    if (this.api.offBLEConnectionStateChange) this.api.offBLEConnectionStateChange(this._connectionListener)
    if (this.api.offBLECharacteristicValueChange) this.api.offBLECharacteristicValueChange(this._valueListener)
    this.callbacks = {}
  }
}
module.exports = { BleSession, sameUuid }
