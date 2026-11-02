<script setup lang="ts">
import { ArrowUpRight, BookOpen } from 'lucide-vue-next'
import { kindNames } from '../api'
import type { Content } from '../api'
defineProps<{book:Content;index?:number}>();defineEmits<{open:[book:Content]}>()
</script>
<template><button class="book-card" data-testid="book-card" @click="$emit('open',book)"><div class="book-cover" :class="`cover-${(index || 0)%5}`"><span class="cover-kicker">橄榄书房 · 精选阅读</span><span class="cover-decoration"/><div class="cover-title">{{ book.title }}</div><span class="cover-author">{{ book.author || '教会与家庭书库' }}</span><BookOpen class="cover-mark" :size="24" :stroke-width="1"/></div><div class="book-meta"><span class="eyebrow">{{ book.tenant_name || '平台精选' }}</span><h3>{{ book.title }}<ArrowUpRight :size="16"/></h3><p>{{ book.author || '作者未标注' }}</p><span class="book-kind">{{ book.metadata?.category || kindNames[book.kind] || '文字阅读' }}<span>免费 / 已授权</span></span></div></button></template>
