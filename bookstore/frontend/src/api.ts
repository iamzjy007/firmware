export type Resource = Record<string, any>
export type Tenant = Resource & { id: number; name: string; slug: string; description?: string }
export type Membership = { tenant: number; tenant_name: string; tenant_slug: string; role: string }
export type User = { id: number; username: string; email: string; is_platform_admin: boolean; memberships: Membership[]; subscriptions?: Resource[] }
export type Content = Resource & { id: number; tenant: number | null; kind: string; title: string; author: string; description: string; body: string; status: string; audience: string; preview: string; warnings: string[]; artifact_url: string; created_at: string; metadata: Resource }
export class ApiError extends Error { constructor(public status: number, message: string, public data?: unknown) { super(message) } }
let csrf = ''
export async function csrfToken() {
  const controller = new AbortController()
  const timeout = window.setTimeout(() => controller.abort(), 25000)
  try {
    const response = await fetch('/api/v1/auth/csrf/', { credentials: 'same-origin', signal:controller.signal })
    if (!response.ok) throw new ApiError(response.status, '无法建立安全会话，请稍后重试。')
    const data = await response.json(); csrf = data.csrfToken || data.csrf_token || ''
    return csrf
  } catch (error) {
    if ((error as Error).name === 'AbortError') throw new ApiError(408, '建立安全会话超时，请检查网络后重试。')
    if(error instanceof ApiError)throw error
    throw new ApiError(0, '无法建立安全会话，请检查网络后重试。')
  } finally { window.clearTimeout(timeout) }
}
function errorText(data: any): string {
  if (typeof data === 'string') return data.slice(0, 200)
  if (data?.detail) return String(data.detail)
  if (data?.error) return String(data.error)
  return Object.entries(data || {}).map(([key, value]) => `${({ username:'用户名', password:'密码', email:'邮箱', file:'文件', title:'标题', license_declaration:'授权声明',license_holder:'权利人 / 来源',expires_at:'到期时间',publish_at:'开始时间',body:'正文',kind:'内容类型',non_field_errors:'信息校验', tenant:'所属空间' } as Resource)[key] || key}：${Array.isArray(value) ? value.join('；') : typeof value === 'object' ? JSON.stringify(value) : value}`).join('；') || '请求失败，请重试。'
}
export async function api<T = Resource>(path: string, options: RequestInit = {}): Promise<T> {
  const method = options.method || 'GET'
  const headers = new Headers(options.headers)
  if (!['GET', 'HEAD'].includes(method)) {
    if (!csrf) await csrfToken()
    headers.set('X-CSRFToken', csrf)
    if (!(options.body instanceof FormData)) headers.set('Content-Type', 'application/json')
  }
  const controller = new AbortController()
  const timeout = window.setTimeout(() => controller.abort(), options.body instanceof FormData ? 60000 : 25000)
  const abort = () => controller.abort()
  options.signal?.addEventListener('abort', abort, { once:true })
  if(options.signal?.aborted)controller.abort()
  let response: Response
  let text: string
  try {
    response = await fetch(`/api/v1/${path.replace(/^\//, '')}`, { ...options, headers, credentials:'same-origin', signal:controller.signal })
    text = await response.text()
  } catch (error) {
    if ((error as Error).name === 'AbortError') throw new ApiError(408, '请求已超时，请检查网络后重试。提交内容已保留。')
    throw new ApiError(0, '无法连接服务，请检查网络后重试。')
  } finally { window.clearTimeout(timeout); options.signal?.removeEventListener('abort',abort) }
  let data: any = null
  if (text) { try { data = JSON.parse(text) } catch { data = { detail: response.ok ? text : '服务暂时不可用，请稍后重试。' } } }
  if (!response.ok) throw new ApiError(response.status, errorText(data), data)
  return data as T
}
export const post = <T = Resource>(path: string, data: unknown = {}) => api<T>(path, { method:'POST', body:JSON.stringify(data) })
export const patch = <T = Resource>(path: string, data: unknown) => api<T>(path, { method:'PATCH', body:JSON.stringify(data) })
export function items<T>(data: { results?: T[] } | T[] | null): T[] { return Array.isArray(data) ? data : data?.results || [] }
export function query(values: Resource): string { const search = new URLSearchParams(); Object.entries(values).forEach(([k,v]) => { if (v !== '' && v !== undefined && v !== null) search.set(k, String(v)) }); return search.toString() }
export function resetCsrf() { csrf = '' }
export const statusNames: Resource = { draft:'草稿',processing:'转换中',ready:'待提交',pending_review:'待审核',approved:'审核通过',published:'已发布',withdrawn:'已撤回',failed:'处理失败',queued:'排队中',running:'处理中',completed:'已完成',succeeded:'已完成',cancelled:'已取消',active:'生效中',pending:'待处理',downloaded:'已下载',applied:'已应用',displayed:'已显示' }
export const kindNames: Resource = {book:'书籍',announcement:'公告',service:'主日安排',choir:'诗班资料',frame:'相框内容'}
export const roleNames: Resource = { owner:'教会负责人',editor:'内容编辑',reviewer:'审核发布',member:'教会成员' }
export function formatDate(value: unknown, time = false) { if (!value) return '—'; const date = new Date(String(value)); return Number.isNaN(date.getTime()) ? String(value) : date.toLocaleDateString('zh-CN', {timeZone:'Asia/Shanghai',year:'numeric',month:'2-digit',day:'2-digit',...(time ? {hour:'2-digit',minute:'2-digit'} : {})}) }
