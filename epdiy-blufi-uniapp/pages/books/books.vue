<template>
  <view class="page">
    <view class="head">
      <text class="title">书单点播</text>
      <text class="ip" v-if="ip">设备 {{ ip }}</text>
    </view>
    <view class="hint">{{ hint }}</view>

    <view class="card" v-for="(item, i) in catalog" :key="item.name">
      <label class="row" @click="toggle(i)">
        <checkbox :checked="item.checked" />
        <view class="meta">
          <text class="name">{{ item.title }}</text>
          <text class="file">{{ item.name }}</text>
        </view>
      </label>
    </view>

    <view class="actions">
      <button type="primary" :disabled="sending || !selectedCount" @click="sendSelected">
        {{ sending ? '下载中…' : ('发送下载 (' + selectedCount + ')') }}
      </button>
      <button @click="refreshStatus" :disabled="sending">刷新状态</button>
      <button type="warn" @click="goReprovision">重新配网</button>
    </view>

    <view class="log-box">
      <view v-for="(line, i) in logs" :key="i" class="log">{{ line }}</view>
    </view>
  </view>
</template>

<script>
const STORAGE_IP = 'epdiy_device_ip'
const STORAGE_DEVICE = 'epdiy_device_ble'
const STORAGE_AUTH = 'epdiy_device_auth'

const CATALOG = [
  {
    title: '逻辑学',
    name: 'logic.epub',
    url: 'https://jrfy-jsyh-2022-1.oss-cn-shanghai.aliyuncs.com/jsy/ot/logic.epub',
    checked: true
  },
  {
    title: '启示天堂',
    name: 'heaven.txt',
    url: 'https://jrfy-jsyh-2022-1.oss-cn-shanghai.aliyuncs.com/jsy/ot/heaven.txt',
    checked: false
  }
]

export default {
  data() {
    return {
      ip: '',
      deviceId: '',
      name: '',
      token: '',
      catalog: CATALOG.map(x => ({ ...x })),
      hint: '勾选测试书籍后点发送，阅读器将通过 Wi-Fi 下载到 books/。开发者工具需勾选「不校验合法域名」。',
      logs: [],
      sending: false
    }
  },
  computed: {
    selectedCount() {
      return this.catalog.filter(x => x.checked).length
    }
  },
  onLoad(options) {
    this.ip = decodeURIComponent(options.ip || '') || uni.getStorageSync(STORAGE_IP) || ''
    this.deviceId = options.deviceId || ''
    this.name = decodeURIComponent(options.name || '')
    const auth = uni.getStorageSync(STORAGE_AUTH) || {}
    this.token = auth.ip === this.ip && (!this.deviceId || auth.deviceId === this.deviceId) ? (auth.token || '') : ''
    if (this.ip) {
      try { uni.setStorageSync(STORAGE_IP, this.ip) } catch (e) {}
    }
    this.refreshStatus()
  },
  methods: {
    addLog(t) {
      const logs = this.logs.slice()
      logs.unshift(t)
      if (logs.length > 40) logs.pop()
      this.logs = logs
    },
    toggle(i) {
      const item = this.catalog[i]
      item.checked = !item.checked
      this.$set ? this.$set(this.catalog, i, item) : (this.catalog = this.catalog.slice())
    },
    async refreshStatus() {
      if (!this.ip) {
        this.hint = '无设备 IP，请重新配网'
        return
      }
      try {
        const r = await new Promise((resolve, reject) => {
          uni.request({
            url: `http://${this.ip}/api/status`,
            timeout: 4000,
            success: resolve,
            fail: reject
          })
        })
        if (r.statusCode === 200 && r.data && r.data.ok) {
          this.hint = `在线 · IP ${r.data.ip || this.ip}`
          this.addLog('状态正常: ' + JSON.stringify(r.data))
        } else {
          this.hint = '设备响应异常，可尝试重新配网'
          this.addLog('状态异常: ' + JSON.stringify(r.data || r.statusCode))
        }
      } catch (e) {
        this.hint = '连不上设备，请确认阅读器 Wi-Fi 已开且同网段'
        this.addLog('探测失败: ' + (e.errMsg || e.message || e))
      }
    },
    async sendSelected() {
      const list = this.catalog.filter(x => x.checked)
      if (!list.length || !this.ip) return
      this.sending = true
      for (const item of list) {
        this.hint = `正在下载 ${item.title}…`
        this.addLog('请求下载 ' + item.name)
        try {
          const r = await new Promise((resolve, reject) => {
            uni.request({
              url: `http://${this.ip}/api/fetch_url`,
              method: 'POST',
              timeout: 120000,
              header: {
                'Content-Type': 'application/json',
                'X-Device-Token': this.token
              },
              data: { url: item.url, name: item.name },
              success: resolve,
              fail: reject
            })
          })
          if (r.statusCode === 200 && r.data && r.data.ok) {
            const speed = r.data.speed_kbps
              ? `，${r.data.speed_kbps} KiB/s，${((r.data.elapsed_ms || 0) / 1000).toFixed(1)} 秒`
              : ''
            this.addLog(`完成 ${item.name} (${r.data.size || 0} 字节${speed})`)
            uni.showToast({ title: item.title + ' 已下载', icon: 'success' })
          } else {
            this.addLog(`失败 ${item.name}: ` + JSON.stringify(r.data || r.statusCode))
            uni.showToast({ title: item.title + ' 失败', icon: 'none' })
          }
        } catch (e) {
          this.addLog(`失败 ${item.name}: ` + (e.errMsg || e.message || e))
          uni.showToast({ title: item.title + ' 失败', icon: 'none' })
        }
      }
      this.sending = false
      this.hint = '下载任务结束；请在阅读器书单中打开'
      this.refreshStatus()
    },
    goReprovision() {
      const deviceId = this.deviceId || (uni.getStorageSync(STORAGE_DEVICE) || {}).deviceId || ''
      const name = this.name || (uni.getStorageSync(STORAGE_DEVICE) || {}).name || ''
      if (!deviceId) {
        uni.reLaunch({ url: '/pages/index/index' })
        return
      }
      uni.redirectTo({
        url: `/pages/device/device?deviceId=${deviceId}&name=${encodeURIComponent(name)}&forceProv=1`
      })
    }
  }
}
</script>

<style scoped>
.page { padding: 24rpx; }
.head { margin-bottom: 8rpx; }
.title { font-size: 36rpx; font-weight: 700; color: #222; display: block; }
.ip { font-size: 24rpx; color: #666; margin-top: 6rpx; display: block; }
.hint { font-size: 26rpx; color: #555; margin: 16rpx 0 24rpx; line-height: 1.5; }
.card { background: #fff; border: 1px solid #e5e7eb; border-radius: 14rpx; padding: 20rpx; margin-bottom: 16rpx; }
.row { display: flex; align-items: flex-start; gap: 16rpx; }
.meta { flex: 1; }
.name { font-size: 30rpx; font-weight: 600; color: #111; display: block; }
.file { font-size: 22rpx; color: #888; margin-top: 6rpx; display: block; word-break: break-all; }
.actions { display: flex; flex-direction: column; gap: 16rpx; margin: 20rpx 0; }
.log-box { background: #111; border-radius: 12rpx; padding: 16rpx; min-height: 200rpx; max-height: 480rpx; overflow-y: auto; }
.log { font-size: 22rpx; color: #9fe6b8; line-height: 1.45; word-break: break-all; margin-bottom: 8rpx; }
</style>
