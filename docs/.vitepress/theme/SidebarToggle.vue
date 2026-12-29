<script setup>
import { onMounted, ref } from 'vue'
import { useSidebar } from 'vitepress/theme'

const STORAGE_KEY = 'rho-sidebar-hidden'
const { hasSidebar } = useSidebar()
const hidden = ref(false)

function apply(value) {
  hidden.value = value
  document.documentElement.classList.toggle('sidebar-hidden', value)
}

function toggle() {
  apply(!hidden.value)
  localStorage.setItem(STORAGE_KEY, hidden.value ? '1' : '0')
}

onMounted(() => apply(localStorage.getItem(STORAGE_KEY) === '1'))
</script>

<template>
  <button
    v-if="hasSidebar"
    type="button"
    class="sidebar-toggle"
    :aria-pressed="hidden"
    :aria-label="hidden ? 'Show sidebar' : 'Hide sidebar'"
    :title="hidden ? 'Show sidebar' : 'Hide sidebar'"
    @click="toggle"
  >
    <svg viewBox="0 0 24 24" width="20" height="20" fill="none" stroke="currentColor" stroke-width="2" aria-hidden="true">
      <rect x="3" y="4" width="18" height="16" rx="2" />
      <path d="M9 4v16" />
    </svg>
  </button>
</template>
