import { computed, reactive } from 'vue'
import { api, ApiError, post, resetCsrf } from './api'
import type { User, Tenant } from './api'
export const state = reactive({ user:null as User|null, ready:false, tenants:[] as Tenant[], tenantId:'', auth:'' as ''|'login'|'register', toast:'', toastError:false })
export const canManage = computed(() => !!state.user && (state.user.is_platform_admin || state.user.memberships?.some(m => m.role !== 'member')))
export const currentMembership = computed(() => state.user?.memberships?.find(m => String(m.tenant) === state.tenantId))
export function notify(text: string, error = false) { state.toast = text; state.toastError = error; setTimeout(() => { if (state.toast === text) state.toast = '' }, 5000) }
let sessionGeneration=0
export async function refreshUser() {
  const run=++sessionGeneration
  try { const data = await api<any>('auth/me/'); if(run!==sessionGeneration)return; state.user = data.user === undefined ? data : data.user; if (!state.user?.username) state.user = null }
  catch (error) { if(run!==sessionGeneration)return; if (error instanceof ApiError && [401,403].includes(error.status)) state.user = null; else throw error }
  finally { if(run===sessionGeneration)state.ready = true }
  if (state.user && !state.tenantId && !state.user.is_platform_admin) state.tenantId = String(state.user.memberships?.find(m => m.role !== 'member')?.tenant || '')
}
export async function logout() { sessionGeneration++; try { await post('auth/logout/'); state.user = null; state.tenantId = ''; resetCsrf(); notify('已安全退出登录') } catch (error) { notify((error as Error).message,true) } }
