<script setup lang="ts">
import { ref } from 'vue';
const props = defineProps<{ busy: boolean; status: string; name: string; url: string }>();
const emit = defineEmits<{ send: [file: File] }>();
const error = ref('');
function select(files: FileList | null) {
  if (props.busy || !files?.length) return;
  if (files.length !== 1) { error.value = '一次只支持一个文件'; return; }
  error.value = ''; emit('send', files[0]!);
}
function paste(event: ClipboardEvent) {
  event.preventDefault();
  if (props.busy) return;
  if (!event.clipboardData?.files.length) { error.value = '剪贴板中没有浏览器可读取的文件，请使用选择文件'; return; }
  select(event.clipboardData.files);
}
</script>
<template>
  <details class="file-clipboard" @keydown.stop @keyup.stop @wheel.stop @pointerdown.stop>
    <summary>文件互传<span v-if="name"> · 已收到文件</span></summary>
    <div class="file-clipboard-body">
      <p>单文件 ≤ 64 MiB；发送完成后在远端文件夹粘贴。</p>
      <input type="file" aria-label="选择一个文件发送到远端" :disabled="busy"
        @change="select(($event.target as HTMLInputElement).files); ($event.target as HTMLInputElement).value = ''">
      <textarea aria-label="在此粘贴本地单个文件" placeholder="点这里，再 Ctrl+V 粘贴本地文件" :disabled="busy" @beforeinput.prevent @paste.stop="paste"></textarea>
      <p role="status">{{ error || status }}</p>
      <a v-if="url" :href="url" :download="name">保存远端文件：{{ name }}</a>
      <p>远端选中文件 Ctrl+C 后在这里保存。浏览器无法写入资源管理器的文件剪贴板。</p>
    </div>
  </details>
</template>
<style scoped>
.file-clipboard { max-width: min(380px, 85vw); color: inherit; }
summary { cursor: pointer; padding: 6px; }
.file-clipboard-body { padding: 10px; max-height: 50vh; overflow: auto; background: #18212e; color: #eee; border-radius: 8px; }
p { font-size: 12px; margin: 6px 0; overflow-wrap: anywhere; }
textarea { box-sizing: border-box; width: 100%; min-height: 48px; margin-top: 8px; }
a { color: #8dd6ff; overflow-wrap: anywhere; }
</style>
