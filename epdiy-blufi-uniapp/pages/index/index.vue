<template>
  <view class="page">
    <view class="hero">
      <text class="title">EPDIY BluFi 配网</text>
      <text class="sub">进入本页后自动搜索；设备名含完整 MAC（如 BLUFI_A1B2C3D4E5F6），匹配后无感连接</text>
    </view>

    <view class="toolbar">
      <switch :checked="autoConnect" @change="onAutoChange" color="#1a7f37" />
      <text class="switch-label">无感自动连接</text>
      <button class="btn" type="primary" size="mini" @click="toggleSearch">{{ searching ? '停止' : '重新搜索' }}</button>
    </view>

    <view class="status">{{ status }}</view>
    <view v-if="lastName" class="remember">上次：{{ lastName }}</view>

    <view v-if="filteredDevices.length === 0" class="empty">暂无设备，请确认阅读器已进入「蓝牙配网」</view>

    <view
      v-for="item in filteredDevices"
      :key="item.deviceId"
      class="card"
      :class="{ prefer: isPrefer(item) }"
      @click="goDevice(item, false)"
    >
      <view class="name">{{ displayName(item) }}</view>
      <view class="meta">RSSI {{ item.RSSI }} · MAC {{ macFromName(item) || '—' }}</view>
    </view>
  </view>
</template>

<script>
const STORAGE_LAST_NAME = 'epdiy_blufi_last_name'
const STORAGE_AUTO = 'epdiy_blufi_auto'
/** 匹配固件广播：BLUFI_ + 12 位十六进制 MAC */
const EPDIY_NAME_RE = /^BLUFI_[0-9A-Fa-f]{12}$/

export default {
  data() {
    return {
      devices: [],
      filteredDevices: [],
      searching: false,
      status: '准备中…',
      autoConnect: true,
      lastName: '',
      connecting: false
    }
  },
  onLoad() {
    this._scanEpoch = 0
    this._active = false
    try {
      const auto = uni.getStorageSync(STORAGE_AUTO)
      if (auto === '' || auto === undefined || auto === null) {
        this.autoConnect = true
      } else {
        this.autoConnect = !!auto
      }
      this.lastName = uni.getStorageSync(STORAGE_LAST_NAME) || ''
    } catch (e) {}
  },
  onShow() {
    this._active = true
    this.connecting = false
    if (!this.searching) {
      this.openBluetoothAdapter()
    }
  },
  onHide() {
    this._active = false
    this.stopBluetoothDevicesDiscovery()
  },
  onUnload() {
    this._active = false
    if (this._deviceFound && uni.offBluetoothDeviceFound) uni.offBluetoothDeviceFound(this._deviceFound)
    this._deviceFound = null
    this.closeBluetoothAdapter()
  },
  methods: {
    displayName(item) {
      return item.name || item.localName || '未知设备'
    },
    macFromName(item) {
      const name = this.displayName(item)
      const m = name.match(/^BLUFI_([0-9A-Fa-f]{12})$/i)
      if (!m) return ''
      const h = m[1].toUpperCase()
      return h.replace(/(.{2})(?=.)/g, '$1:')
    },
    isEpdiyDevice(item) {
      return EPDIY_NAME_RE.test(this.displayName(item))
    },
    isPrefer(item) {
      const name = this.displayName(item)
      return this.lastName && name.toUpperCase() === this.lastName.toUpperCase()
    },
    onAutoChange(e) {
      this.autoConnect = !!(e.detail && e.detail.value)
      try {
        uni.setStorageSync(STORAGE_AUTO, this.autoConnect)
      } catch (err) {}
    },
    filterDevices(devices) {
      /* 只展示 EPDIY BluFi 命名设备，避免杂设备干扰无感连接 */
      let result = (devices || []).filter(d => this.isEpdiyDevice(d))
      result.sort((a, b) => (b.RSSI || -999) - (a.RSSI || -999))
      result = result.slice(0, 64)
      this.devices = result
      this.filteredDevices = result
      this.tryAutoConnect(result)
    },
    tryAutoConnect(list) {
      if (!this.autoConnect || this.connecting || !list || list.length === 0) return
      let target = null
      if (this.lastName) {
        target = list.find(d => this.displayName(d).toUpperCase() === this.lastName.toUpperCase())
      }
      if (!target) {
        /* 信号最强的一台 */
        target = list[0]
      }
      if (!target) return
      /* 给扫描一点时间稳定 RSSI；若已记住设备则更快连 */
      const delay = this.isPrefer(target) ? 400 : 1200
      if (this._autoTimer) return
      this._autoTimer = setTimeout(() => {
        this._autoTimer = null
        if (!this._active || !this.searching || !this.autoConnect || this.connecting) return
        const fresh = this.filteredDevices
        let pick = null
        if (this.lastName) {
          pick = fresh.find(d => this.displayName(d).toUpperCase() === this.lastName.toUpperCase())
        }
        if (!pick && fresh.length) pick = fresh[0]
        if (pick) this.goDevice(pick, true)
      }, delay)
    },
    toggleSearch() {
      if (this.searching) {
        this.stopBluetoothDevicesDiscovery()
      } else {
        this.devices = []
        this.filteredDevices = []
        this.openBluetoothAdapter()
      }
    },
    scanDeadline(epoch) {
      if (this._scanDeadline) clearTimeout(this._scanDeadline)
      this._scanDeadline = setTimeout(() => {
        if (!this._active || epoch !== this._scanEpoch) return
        this.stopBluetoothDevicesDiscovery()
        this.status = '搜索超时，请重试'
      }, 8000)
    },
    clearScanDeadline() {
      if (this._scanDeadline) clearTimeout(this._scanDeadline)
      this._scanDeadline = null
    },
    openBluetoothAdapter() {
      if (!this._active || this._openingAdapter) return
      this._openingAdapter = true
      const epoch = this._scanEpoch
      this.scanDeadline(epoch)
      this.status = '打开蓝牙…'
      uni.openBluetoothAdapter({
        success: () => {
          if (!this._active || epoch !== this._scanEpoch) return
          this._openingAdapter = false
          this.clearScanDeadline()
          this.startBluetoothDevicesDiscovery()
        },
        fail: (res) => {
          if (!this._active || epoch !== this._scanEpoch) return
          this._openingAdapter = false
          this.clearScanDeadline()
          const msg = (res && res.errMsg) || '蓝牙初始化失败'
          if (res && res.errCode === 10001) {
            uni.showModal({ title: '提示', content: '请检查手机蓝牙是否打开', showCancel: false })
            this.status = '蓝牙未打开'
          } else {
            uni.showModal({ title: '提示', content: msg, showCancel: false })
            this.status = '初始化失败'
          }
        }
      })
    },
    startBluetoothDevicesDiscovery() {
      if (!this._active) return
      const epoch = this._scanEpoch
      this.onBluetoothDeviceFound()
      if (this._discoveryStarted) return
      this._discoveryStarted = true
      this.scanDeadline(epoch)
      uni.startBluetoothDevicesDiscovery({
        allowDuplicatesKey: true,
        success: () => {
          if (!this._active || epoch !== this._scanEpoch) {
            if (!this._active) uni.stopBluetoothDevicesDiscovery()
            return
          }
          this.clearScanDeadline()
          this.searching = true
          this.status = this.autoConnect
            ? '无感搜索中，发现 BLUFI_+MAC 将自动连接…'
            : '正在搜索 EPDIY 设备…'
          this.onBluetoothDeviceFound()
        },
        fail: (res) => {
          if (!this._active || epoch !== this._scanEpoch) return
          this.clearScanDeadline()
          this._discoveryStarted = false
          this.status = '搜索失败: ' + ((res && res.errMsg) || '')
        }
      })
    },
    stopBluetoothDevicesDiscovery() {
      this._scanEpoch++
      this.clearScanDeadline()
      this._openingAdapter = false
      if (this._autoTimer) {
        clearTimeout(this._autoTimer)
        this._autoTimer = null
      }
      uni.stopBluetoothDevicesDiscovery()
      this._discoveryStarted = false
      this.searching = false
      this.status = '已停止搜索'
    },
    onBluetoothDeviceFound() {
      if (this._deviceFound) return
      this._deviceFound = (res) => {
        if (!this._active || !this.searching || this.connecting) return
        ;(res.devices || []).forEach(device => {
          if (!this.isEpdiyDevice(device)) return
          const found = this.devices.slice()
          const idx = found.findIndex(d => d.deviceId === device.deviceId)
          if (idx === -1) found.push(device)
          else found[idx] = Object.assign({}, found[idx], device)
          this.filterDevices(found)
        })
      }
      uni.onBluetoothDeviceFound(this._deviceFound)
    },
    goDevice(item, fromAuto) {
      if (this.connecting) return
      this.connecting = true
      const name = this.displayName(item)
      try {
        uni.setStorageSync(STORAGE_LAST_NAME, name)
        this.lastName = name
      } catch (e) {}
      this.status = (fromAuto ? '无感连接 ' : '连接 ') + name
      this.stopBluetoothDevicesDiscovery()
      uni.navigateTo({
        url: '/pages/device/device?deviceId=' + item.deviceId + '&name=' + encodeURIComponent(name) + '&auto=1',
        fail: () => {
          this.connecting = false
          if (this._active) this.openBluetoothAdapter()
        }
      })
    },
    closeBluetoothAdapter() {
      this._scanEpoch++
      this.clearScanDeadline()
      if (this._autoTimer) {
        clearTimeout(this._autoTimer)
        this._autoTimer = null
      }
      try {
        uni.stopBluetoothDevicesDiscovery()
      } catch (e) {}
      try {
        uni.closeBluetoothAdapter()
      } catch (e) {}
      this._discoveryStarted = false
      this.searching = false
    }
  }
}
</script>

<style scoped>
.page { padding: 24rpx; }
.hero { margin-bottom: 24rpx; }
.title { display: block; font-size: 40rpx; font-weight: 600; color: #1a1a1a; }
.sub { display: block; margin-top: 12rpx; font-size: 26rpx; color: #666; line-height: 1.5; }
.toolbar { display: flex; gap: 16rpx; align-items: center; margin-bottom: 16rpx; }
.switch-label { flex: 1; font-size: 28rpx; color: #333; }
.btn { margin: 0; }
.status { font-size: 24rpx; color: #888; margin-bottom: 8rpx; }
.remember { font-size: 24rpx; color: #1a7f37; margin-bottom: 20rpx; }
.empty { padding: 80rpx 20rpx; text-align: center; color: #999; font-size: 28rpx; }
.card { background: #fff; border-radius: 16rpx; padding: 28rpx; margin-bottom: 16rpx; border: 2rpx solid transparent; }
.card.prefer { border-color: #1a7f37; }
.name { font-size: 32rpx; color: #222; font-weight: 500; }
.meta { margin-top: 8rpx; font-size: 22rpx; color: #999; word-break: break-all; }
</style>
