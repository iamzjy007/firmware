<script setup lang="ts">import { statusNames } from '../api'; defineProps<{status:string}>()</script>
<template><span class="badge" :class="status">{{ statusNames[status] || status }}</span></template>
