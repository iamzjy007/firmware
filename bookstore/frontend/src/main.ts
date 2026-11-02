import { createApp } from 'vue'
import { createRouter, createWebHistory } from 'vue-router'
import App from './App.vue'
import Home from './views/Home.vue'
import Church from './views/Church.vue'
import Library from './views/Library.vue'
import Admin from './views/Admin.vue'
import './style.css'
const router = createRouter({ history:createWebHistory(), routes:[{path:'/',name:'home',component:Home},{path:'/church/:slug',name:'church',component:Church},{path:'/library',name:'library',component:Library},{path:'/admin/:section?',component:Admin,beforeEnter:to=>!to.params.section||['overview','books','announcements','frames','tenants','members','accounts','jobs','audit','devices'].includes(String(to.params.section))?true:'/admin'},{path:'/:pathMatch(.*)*',redirect:'/'}], scrollBehavior:()=>({top:0}) })
createApp(App).use(router).mount('#app')
