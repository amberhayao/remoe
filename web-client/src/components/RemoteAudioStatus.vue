<script setup lang="ts">
defineProps<{ message: string; blocked: boolean }>();
defineEmits<{ resume: [] }>();
</script>

<template>
  <div class="inline-actions" @keydown.stop @keyup.stop @pointerdown.stop>
    <span role="status">{{ message }}</span>
    <button v-if="blocked" type="button" class="secondary small" @click="$emit('resume')">播放声音</button>
  </div>
</template>
