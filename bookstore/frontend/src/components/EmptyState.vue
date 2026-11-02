<script setup lang="ts">
import { BookOpen } from 'lucide-vue-next'
defineProps<{title:string; description?:string}>()
</script>
<template><div class="empty-state"><div class="empty-icon"><BookOpen :size="25" :stroke-width="1.4"/></div><h3>{{ title }}</h3><p v-if="description">{{ description }}</p><slot/></div></template>
