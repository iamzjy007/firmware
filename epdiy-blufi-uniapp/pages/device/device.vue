<template>
  <view class="page">
    <view class="head">
      <text class="name">{{ name || '未命名设备' }}</text>
      <text class="state" :class="connected ? 'ok' : ''">{{ connected ? '已连接' : '未连接' }}</text>
    </view>
    <view class="hint" :class="provSuccess ? 'hint-ok' : ''">{{ hint }}</view>
    <view v-if="wifiStateText" class="wifi-state">WiFi：{{ wifiStateText }}</view>
    <view class="legend">状态码：0=成功拿IP · 1=失败 · 2=连接中(≠成功) · 3=已连无IP</view>

    <!-- 已有 IP：快捷入口 -->
    <view v-if="deviceIp && !showNetConfigModal" class="success-card">
      <text class="success-title">已获取 IP</text>
      <text class="success-line">阅读器 IP：{{ deviceIp }}</text>
      <text class="success-tip">可进入书单点播，或重新配置 Wi-Fi。</text>
      <view class="success-btns">
        <button type="primary" size="mini" @click="goBooks">进入书单</button>
        <button size="mini" @click="openNetConfig">重新配网</button>
      </view>
    </view>

    <view v-if="provSuccess && !deviceIp" class="success-card">
      <text class="success-title">Wi-Fi 已连接</text>
      <text class="success-line">正在读取 IP，读到后会自动进入书单</text>
    </view>

    <view class="actions">
      <button size="mini" @click="connectBlueTooth" :disabled="connected || bleConnecting">重连</button>
      <button size="mini" @click="sendCommandGetStatus" :disabled="!ready">查询WiFi</button>
      <button size="mini" type="primary" @click="openNetConfig" :disabled="!ready">配网</button>
      <button size="mini" @click="goBooks" :disabled="!deviceIp">书单</button>
    </view>

    <view class="log-box">
      <view v-for="(log, i) in logs" :key="i" class="log" :class="log.kind">{{ log.text }}</view>
    </view>

    <view v-if="showNetConfigModal" class="modal-mask" @click="onCancelNetConfig">
      <view class="modal" @click.stop>
        <view class="modal-title">配置 Wi-Fi</view>
        <picker :range="wifiLabels" :value="selectedWifiIndex" @change="onWifiPickerChange">
          <view class="picker">热点：{{ wifiLabels[selectedWifiIndex] || '请先刷新列表' }}</view>
        </picker>
        <button size="mini" @click="onRefreshWifiList">刷新周边 Wi-Fi</button>
        <input class="input" v-model="ssid" placeholder="SSID（可手动填写）" />
        <input class="input" v-model="password" :password="!passwordVisible" placeholder="密码" />
        <label class="check" @click="passwordVisible = !passwordVisible">
          <checkbox :checked="passwordVisible" /> 显示密码
        </label>
        <view class="modal-btns">
          <button size="mini" @click="onCancelNetConfig">取消</button>
          <button size="mini" type="primary" @click="onConfirmNetConfig" :disabled="connectingAp">
            {{ connectingAp ? '连接中…' : '开始配网' }}
          </button>
        </view>
      </view>
    </view>
  </view>
</template>

<script>
const BlufiProtocol = require('../../blufi/blufi.js')
const Constants = require('../../blufi/constants.js')
const { BleSession } = require('../../blufi/session.js')

const STORAGE_IP = 'epdiy_device_ip'
const STORAGE_DEVICE = 'epdiy_device_ble'
const STORAGE_TOKEN = 'epdiy_device_token'
const STORAGE_AUTH = 'epdiy_device_auth'

const WIFI_STATE_MAP = {
  0: '已连接并拿到 IP（成功）',
  1: '连接失败',
  2: '正在连接中（尚未成功）',
  3: '已连路由器但还没有 IP'
}

export default {
  data() {
    return {
      deviceId: '',
      name: '',
      connected: false,
      bleConnecting: false,
      writeReady: false,
      notifyReady: false,
      hint: '正在连接…',
      wifiStateText: '',
      logs: [],
      showNetConfigModal: false,
      forceProv: false,
      ssid: '',
      password: '',
      wifiList: [],
      selectedWifiIndex: 0,
      passwordVisible: false,
      connectingAp: false,
      provSuccess: false,
      successSsid: '',
      deviceIp: '',
      _pollTimer: null,
      _pollLeft: 0,
      _autoNavigated: false,
      _lastWifiCode: -1
    }
  },
  computed: {
    ready() {
      return this.connected && this.writeReady && this.notifyReady
    },
    wifiLabels() {
      return (this.wifiList || []).map(w => `${w.ssid} (${w.rssi})`)
    }
  },
  onLoad(options) {
    this._active = true
    this._pageEpoch = 1
    this._timers = new Set()
    this._scanGeneration = 0
    this.deviceId = options.deviceId || ''
    try { this.name = decodeURIComponent(options.name || '') } catch (e) { this.name = '' }
    this.forceProv = options.forceProv === '1' || options.forceProv === 'true'
    try {
      uni.setStorageSync(STORAGE_DEVICE, { deviceId: this.deviceId, name: this.name })
    } catch (e) {}
    // BLE 设备页只接受本次连接实时上报的 IP，避免把上次缓存误报成当前状态。
    this.deviceIp = ''
    this.createBLEConnection(this.deviceId)
  },
  onShow() {
    if (this._active) return
    this._active = true
    this.createBLEConnection(this.deviceId)
  },
  onHide() { this.releaseSession() },
  onUnload() { this.releaseSession() },
  methods: {
    releaseSession() {
      this._active = false
      this._pageEpoch++
      this.clearPoll()
      for (const timer of this._timers || []) clearTimeout(timer)
      if (this._timers) this._timers.clear()
      if (this._pairTask && this._pairTask.abort) this._pairTask.abort()
      this._pairTask = null
      this.connected = this.writeReady = this.notifyReady = this.bleConnecting = false
      if (this._cancelPair) this._cancelPair()
      if (this._session) this._session.dispose()
      this._session = null
      this.connectingAp = false
      this._scanPending = false
      this._scanGeneration++
      this._statusPending = false
      this.password = ''
      uni.hideLoading()
    },
    later(callback, delay) {
      const epoch = this._pageEpoch
      const timer = setTimeout(() => {
        this._timers.delete(timer)
        if (this._active && epoch === this._pageEpoch) callback()
      }, delay)
      this._timers.add(timer)
      return timer
    },
    addLog(text, kind) {
      const logs = this.logs.slice()
      logs.push({ text, kind: kind || 'info' })
      if (logs.length > 80) logs.shift()
      this.logs = logs
    },
    clearPoll() {
      if (this._pollTimer) {
        clearInterval(this._pollTimer)
        this._pollTimer = null
      }
      this._pollLeft = 0
    },
    explainWifiStatus(code) {
      const n = Number(code)
      return WIFI_STATE_MAP[n] || ('未知状态 ' + code)
    },
    _ipFromText(text) {
      const m = String(text || '').match(/(\d{1,3}(?:\.\d{1,3}){3})/)
      if (!m) return ''
      const parts = m[1].split('.').map(n => Number(n))
      if (parts.some(n => n > 255) || m[1] === '0.0.0.0') return ''
      return m[1]
    },
    saveIp(ip) {
      if (!ip) return
      this.deviceIp = ip
      try { uni.setStorageSync(STORAGE_IP, ip) } catch (e) {}
    },
    async pairDevice(ip) {
      if (!ip || !this._active) return false
      const epoch = this._pageEpoch
      const deviceId = this.deviceId
      try {
        const response = await new Promise((resolve, reject) => {
          let settled = false
          const finish = (error, value) => {
            if (settled) return
            settled = true
            clearTimeout(timer)
            this._cancelPair = null
            if (error) reject(error)
            else resolve(value)
          }
          const timer = setTimeout(() => {
            if (this._pairTask && this._pairTask.abort) this._pairTask.abort()
            finish(new Error('Pair request timed out'))
          }, 5500)
          this._cancelPair = () => finish(new Error('Pair request cancelled'))
          this._pairTask = uni.request({ url: 'http://' + ip + '/api/pair', timeout: 5000,
            success: value => finish(null, value), fail: error => finish(error) })
        })
        if (!this._active || epoch !== this._pageEpoch || ip !== this.deviceIp) return false
        if (response.statusCode === 200 && response.data && typeof response.data.token === 'string' && response.data.token) {
          uni.setStorageSync(STORAGE_AUTH, { deviceId, ip, token: response.data.token })
          uni.setStorageSync(STORAGE_TOKEN, response.data.token)
          this.addLog('设备授权已保存', 'recv')
          return true
        }
      } catch (e) {
        if (this._active && epoch === this._pageEpoch) this.addLog('设备授权暂未取得，请在阅读器开启配网后重试', 'info')
      } finally {
        if (epoch === this._pageEpoch) this._pairTask = null
      }
      return false
    },
    goBooks() {
      if (!this.deviceIp) {
        uni.showToast({ title: '还没有 IP', icon: 'none' })
        return
      }
      uni.redirectTo({
        url: `/pages/books/books?ip=${encodeURIComponent(this.deviceIp)}&deviceId=${this.deviceId}&name=${encodeURIComponent(this.name || '')}`
      })
    },
    async maybeEnterBooks() {
      if (!this._active || this._autoNavigated || !this.deviceIp) return
      this._autoNavigated = true
      const epoch = this._pageEpoch
      const ip = this.deviceIp
      this.hint = '已检测到 IP ' + ip + '，正在绑定设备…'
      const paired = await this.pairDevice(ip)
      if (!this._active || epoch !== this._pageEpoch) return
      if (!paired) {
        this._autoNavigated = false
        this.hint = '已连 Wi-Fi，但设备授权未取得；请在阅读器开启配网后重试'
        return
      }
      this.hint = '已检测到 IP ' + ip + '，进入书单…'
      this.later(() => this.goBooks(), 500)
    },
    markSuccess(ssid, ip) {
      if (!this._active || (this.connectingAp && this.successSsid && ssid && ssid !== this.successSsid)) return
      const duplicate = this.provSuccess && this.deviceIp === ip
      this.clearPoll()
      this.connectingAp = false
      this.showNetConfigModal = false
      this.forceProv = false
      this.provSuccess = true
      this._lastWifiCode = 0
      if (ssid) this.successSsid = ssid
      if (ip) this.saveIp(ip)
      this.wifiStateText = this.explainWifiStatus(0)
      this.hint = ip ? `配网成功，IP ${ip}` : '配网成功'
      this.addLog(`配网成功 SSID=${this.successSsid || '-'} IP=${this.deviceIp || '-'}`, 'recv')
      if (!duplicate) uni.showToast({ title: '配网成功', icon: 'success', duration: 2000 })
      if (this.deviceIp) {
        this.maybeEnterBooks()
      }
    },
    getBlufiInstance() {
      this.blufi = new BlufiProtocol()
      this.blufi.setCallback('onVersionReceived', (v) => {
        this.addLog('BluFi 版本: ' + v, 'recv')
      })
      this.blufi.setCallback('onWifiListReceived', (list) => {
        if (!this._active || !this._scanPending) return
        this._scanPending = false
        uni.hideLoading()
        this.addLog('收到 WiFi 列表: ' + list.length + ' 个', 'recv')
        this.wifiList = (list || []).map(item => ({ ...item, ssidRssi: item.ssid }))
        if (this.wifiList.length > 0 && !this.ssid) {
          this.selectedWifiIndex = 0
          this.ssid = this.wifiList[0].ssid
        }
      })
      this.blufi.setCallback('onWifiStatusChanged', (st) => {
        if (!this._active || (this.connectingAp && !this._session.credentialsSent)) return
        if (this.connectingAp && st.staSsid && st.staSsid !== this.successSsid) return
        const code = Number(
          st && (st.staConnStatus != null ? st.staConnStatus : (st.conn != null ? st.conn : st.status))
        )
        const text = this.explainWifiStatus(code)
        this.wifiStateText = text
        /* 相同状态不刷屏，避免轮询刷出几十行 conn=2 */
        if (this._lastWifiCode !== code) {
          this._lastWifiCode = code
          this.addLog(`WiFi状态码=${code} → ${text}`, 'recv')
        }
        // 0=成功拿到IP；2=仍在连接（不是成功！）
        if (code === Constants.WIFI_STATUS.STA_CONN_SUCCESS) {
          if (st.staSsid) this.successSsid = st.staSsid
          this.provSuccess = true
          this.connectingAp = false
          const ip = st.staIp || this._ipFromText(JSON.stringify(st || {}))
          if (ip) {
            this.markSuccess(st.staSsid || this.ssid, ip)
          } else if (!this.deviceIp) {
            this.hint = 'Wi-Fi 已连上，正在读取 IP…'
          }
          return
        }
        if (code === Constants.WIFI_STATUS.STA_CONN_FAIL) {
          this.clearPoll()
          this.connectingAp = false
          this.hint = '连接路由器失败（状态1），请检查密码'
          uni.showToast({ title: '连接失败', icon: 'none' })
        } else if (code === Constants.WIFI_STATUS.STA_CONN_CONNECTING) {
          this.hint = '正在连接中（状态2≠成功，请稍候）…'
        } else if (code === Constants.WIFI_STATUS.STA_CONN_NO_IP) {
          this.hint = '已连路由器，等待 DHCP 分配 IP（状态3）…'
        }
      })
      this.blufi.setCallback('onCustomData', (text) => {
        if (!this._active || (this.connectingAp && !this._session.credentialsSent)) return
        const ip = this._ipFromText(String(text || '').match(/OK\s*IP=([0-9.]+)/i) ? text : '')
        if (!ip) return
        if (this.deviceIp === ip && this._autoNavigated) return
        this.addLog('收到设备 IP', 'recv')
        this.markSuccess(this.ssid || this.successSsid, ip)
      })
      this.blufi.setCallback('onNegotiationComplete', () => {
        this.addLog('协商完成', 'recv')
      })
    },
    connectBlueTooth() {
      this.createBLEConnection(this.deviceId)
    },
    async createBLEConnection(deviceId) {
      if (!this._active) return
      const epoch = this._pageEpoch
      if (!this._session) {
        this.getBlufiInstance()
        this._session = new BleSession(uni, this.blufi, {
          onState: state => {
            if (!this._active) return
            this.connected = state.ready
            this.writeReady = state.ready
            this.notifyReady = state.ready
            this.bleConnecting = state.connecting
          },
          onDisconnected: () => {
            if (!this._active) return
            this.clearPoll()
            this.connectingAp = false
            this._scanPending = false
            uni.hideLoading()
            if (!this.provSuccess) this.hint = '连接已断开，请重连后重试'
          }
        })
      }
      if (this.bleConnecting || this.ready) return
      this.deviceIp = ''
      this.provSuccess = false
      this._autoNavigated = false
      this._lastWifiCode = -1
      this.hint = '连接中…'
      try {
        await this._session.connect(deviceId)
        if (!this._active || epoch !== this._pageEpoch) return
        this.hint = '已连接，正在检测配网状态…'
        if (this.forceProv) this.openNetConfig()
        else {
          this.sendCommandGetStatus()
          this.startStatusPoll()
        }
      } catch (error) {
        if (!this._active || epoch !== this._pageEpoch) return
        this.hint = '连接失败，请重试'
        this.addLog(error.message || 'BLE 连接失败', 'info')
      }
    },
    closeBLEConnection() {
      if (this._session) this._session.disconnect()
    },
    openNetConfig() {
      if (!this.ready || this.connectingAp) return
      this.forceProv = true
      this.showNetConfigModal = true
      this.sendCommandScanWiFiList()
    },
    onCancelNetConfig() {
      this.showNetConfigModal = false
      this._pageEpoch++
      this.password = ''
      this.clearPoll()
      this._scanPending = false
      this._scanGeneration++
      uni.hideLoading()
      if (this._session && (this.connectingAp || this._session.provisioning)) {
        this._session.disconnect()
        this.connectingAp = false
        this.hint = '配网操作已取消，请重连后重试'
      }
    },
    onRefreshWifiList() {
      this.sendCommandScanWiFiList()
    },
    onWifiPickerChange(e) {
      const idx = Number(e.detail.value)
      this.selectedWifiIndex = idx
      if (this.wifiList[idx]) this.ssid = this.wifiList[idx].ssid
    },
    startStatusPoll() {
      this.clearPoll()
      const epoch = this._pageEpoch
      this._pollLeft = 20
      this._pollTimer = setInterval(async () => {
        if (!this._active || epoch !== this._pageEpoch || !this.ready || this.deviceIp) {
          this.clearPoll()
          return
        }
        if (this._statusPending) return
        this._pollLeft--
        await this.sendCommandGetStatus()
        if (this._pollLeft <= 0 && epoch === this._pageEpoch && !this.deviceIp) {
          this.clearPoll()
          this.connectingAp = false
          this.hint = '暂未拿到 IP，可手动查询或重新配网'
        }
      }, 1500)
    },
    async onConfirmNetConfig() {
      if (!this.ready || this.connectingAp) return
      // Spaces are valid SSID bytes; validate UTF-8 length without trimming.
      const ssid = this.ssid || ''
      const password = this.password || ''
      if (!ssid || this.blufi.stringToBytes(ssid).length > 32 || this.blufi.stringToBytes(password).length > 64) {
        uni.showToast({ title: 'SSID或密码字节长度不正确', icon: 'none' })
        return
      }
      const epoch = this._pageEpoch
      this.clearPoll()
      this.deviceIp = ''
      this.connectingAp = true
      this.provSuccess = false
      this.successSsid = ssid
      this._autoNavigated = false
      this.hint = '正在发送配网信息…'
      try {
        await this._session.provision(ssid, password)
        if (!this._active || epoch !== this._pageEpoch) return
        this.password = ''
        if (this.provSuccess && this.deviceIp) return
        this.hint = '正在连接路由器，请稍候…'
        this.startStatusPoll()
      } catch (error) {
        if (!this._active || epoch !== this._pageEpoch) return
        this.connectingAp = false
        this.hint = '配网信息发送失败，请重连后重试'
        this.addLog('配网发送中止', 'info')
      }
    },
    async sendCommandGetStatus() {
      if (!this.ready || this._statusPending || this._session.provisioning) return false
      this._statusPending = true
      try { return await this._sendBuffer(() => this.blufi.getBlufiBuildPacketGetWiFiStatus()) }
      finally { this._statusPending = false }
    },
    async sendCommandScanWiFiList() {
      if (!this.ready || this._scanPending || this._session.provisioning) return
      this._scanPending = true
      const generation = ++this._scanGeneration
      uni.showLoading({ title: '扫描中…' })
      const epoch = this._pageEpoch
      const sent = await this._sendBuffer(() => this.blufi.getBlufiBuildPacketGetScanWiFiList(), '扫描周边 WiFi')
      if (!this._active || epoch !== this._pageEpoch) return
      if (!sent) this._scanPending = false
      this.later(() => {
        if (generation !== this._scanGeneration) return
        this._scanPending = false
        uni.hideLoading()
      }, sent ? 12000 : 0)
    },
    async _sendBuffer(buildPacket, logMsg) {
      if (!this.ready || !this._active) return false
      const epoch = this._pageEpoch
      if (logMsg) this.addLog(logMsg, 'send')
      try {
        await this._session.send(buildPacket)
        return true
      } catch (error) {
        if (this._active && epoch === this._pageEpoch) this.addLog('发送失败，请重连后重试', 'info')
        return false
      }
    }
  }
}
</script>

<style scoped>
.page { padding: 24rpx; }
.head { display: flex; justify-content: space-between; align-items: center; }
.name { font-size: 34rpx; font-weight: 600; color: #222; max-width: 70%; }
.state { font-size: 24rpx; color: #999; }
.state.ok { color: #1a7f37; }
.hint { margin: 16rpx 0 8rpx; font-size: 26rpx; color: #666; line-height: 1.45; }
.hint-ok { color: #1a7f37; font-weight: 600; }
.wifi-state { font-size: 24rpx; color: #444; margin-bottom: 8rpx; }
.legend { font-size: 22rpx; color: #888; margin-bottom: 16rpx; line-height: 1.4; }
.success-card {
  background: #e8f8ee;
  border: 1px solid #9dd4b0;
  border-radius: 16rpx;
  padding: 28rpx;
  margin-bottom: 24rpx;
}
.success-title { display: block; font-size: 36rpx; font-weight: 700; color: #146c2e; margin-bottom: 12rpx; }
.success-line { display: block; font-size: 28rpx; color: #244; margin: 6rpx 0; }
.success-tip { display: block; font-size: 24rpx; color: #567; margin: 16rpx 0 20rpx; line-height: 1.5; }
.success-btns { display: flex; gap: 16rpx; flex-wrap: wrap; }
.actions { display: flex; flex-wrap: wrap; gap: 12rpx; margin-bottom: 24rpx; }
.log-box { background: #111; border-radius: 12rpx; padding: 16rpx; min-height: 320rpx; max-height: 640rpx; overflow-y: auto; }
.log { font-size: 22rpx; color: #ccc; line-height: 1.5; word-break: break-all; }
.log.send { color: #7dd3fc; }
.log.recv { color: #86efac; }
.modal-mask { position: fixed; left: 0; right: 0; top: 0; bottom: 0; background: rgba(0,0,0,.45); display: flex; align-items: center; justify-content: center; z-index: 99; }
.modal { width: 86%; background: #fff; border-radius: 16rpx; padding: 28rpx; }
.modal-title { font-size: 32rpx; font-weight: 600; margin-bottom: 20rpx; }
.picker { background: #f3f4f6; padding: 18rpx; border-radius: 10rpx; margin-bottom: 16rpx; font-size: 28rpx; }
.input { background: #f3f4f6; padding: 18rpx; border-radius: 10rpx; margin: 12rpx 0; font-size: 28rpx; }
.check { display: flex; align-items: center; font-size: 26rpx; color: #555; margin: 8rpx 0 20rpx; }
.modal-btns { display: flex; justify-content: flex-end; gap: 16rpx; }
</style>
