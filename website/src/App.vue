<script setup>
import { computed, ref, watch } from 'vue'
import { useI18n } from 'vue-i18n'
import { ESPLoader, Transport } from 'esptool-js'
import { setLocale } from './i18n'
import DownloadPage from './DownloadPage.vue'
import { downloads, loadDownloads, pickLatestAsset } from './downloads'
import productPhoto from './assets/sticks3.png'
// 版本号以仓库根目录 VERSION 文件为准（单一版本来源），避免与 package.json 脱节
import appVersion from '../../VERSION?raw'

const { locale, t } = useI18n()
const version = appVersion.trim()
const githubUrl = 'https://github.com/Haobot/VoiceStickPlus'
const releaseDownloadBase = `https://github.com/Haobot/VoiceStickPlus/releases/download/v${version}`
const macDownloadUrl = `${releaseDownloadBase}/VoiceStick-${version}.dmg`
// Windows 安装包按站点当前语言选 culture：zh-CN / en-US 两个 MSI（WiX 4 逐 culture 产出）
const windowsDownloadUrl = computed(
  () => `${releaseDownloadBase}/VoiceStick_${version}_${locale.value === 'zh-CN' ? 'zh-CN' : 'en-US'}.msi`,
)

// hash 路由：#/download 切换到下载页（无 vue-router，GitHub Pages 静态托管无需 404 回退）
const currentHash = ref(window.location.hash)
window.addEventListener('hashchange', () => {
  currentHash.value = window.location.hash
})
const showDownloads = computed(() => currentHash.value === '#/download')
watch(showDownloads, (visible) => {
  if (visible) {
    window.scrollTo(0, 0)
  }
})

// hero 下载按钮运行时从 downloads.json 取最新版真实 URL（消除构建期 VERSION
// 与已发布 Release 不同步的 404 风险）；加载中/失败回退上面构建期拼接的 URL
loadDownloads()
const heroMacUrl = computed(() => {
  const data = downloads.value.state === 'ready' ? downloads.value.data : null
  return (
    pickLatestAsset(data, (asset) => asset.platform === 'macos' && asset.name.endsWith('.dmg'))?.url
    || pickLatestAsset(data, (asset) => asset.platform === 'macos')?.url
    || macDownloadUrl
  )
})
const heroWindowsUrl = computed(() => {
  const data = downloads.value.state === 'ready' ? downloads.value.data : null
  const preferred = locale.value === 'zh-CN' ? 'zh-CN.msi' : 'en-US.msi'
  return (
    pickLatestAsset(data, (asset) => asset.platform === 'windows' && asset.name.endsWith(preferred))?.url
    || pickLatestAsset(data, (asset) => asset.platform === 'windows' && asset.name.endsWith('.msi'))?.url
    || windowsDownloadUrl.value
  )
})
// 固件同源托管（Pages 与国内 COS 整站均由 CI 部署时从最新 Release 同步到
// /firmware/latest/），避免 GitHub release-assets 域无 CORS 头导致浏览器
// fetch 跨域失败（Failed to fetch）。
const firmwareBaseUrl = `${import.meta.env.BASE_URL}firmware/latest/`
const defaultFirmwareUrl = `${firmwareBaseUrl}voicestick-firmware-sticks3-merged-${version}.bin`
const firmwareManifestUrl = `${firmwareBaseUrl}manifest.json`
const firmwareUrl = ref(defaultFirmwareUrl)
const firmwareFallbackUrl = ref('')
const firmwareManifest = ref(null)
const appResetSequence = 'D0|R1|W100|R0|W500|D0'

const languageLabel = computed(() => (locale.value === 'zh-CN' ? t('language.en') : t('language.zh')))
const nextLocale = computed(() => (locale.value === 'zh-CN' ? 'en-US' : 'zh-CN'))
const serialSupported = computed(() => typeof navigator !== 'undefined' && 'serial' in navigator)
const canFlash = computed(() => serialSupported.value && !flashing.value)

const flashing = ref(false)
const flashStatus = ref('idle')
const flashProgress = ref(0)
const flashLog = ref([])
const connectedChip = ref('')
const firmwareSize = ref('')

const terminal = {
  clean() {
    flashLog.value = []
  },
  write(data) {
    appendLog(data)
  },
  writeLine(data) {
    appendLog(data)
  },
}

function toggleLanguage() {
  setLocale(nextLocale.value)
}

function appendLog(data) {
  const lines = String(data)
    .split(/\r?\n/)
    .map((line) => line.trim())
    .filter(Boolean)

  if (lines.length === 0) {
    return
  }

  flashLog.value = [...flashLog.value, ...lines].slice(-12)
}

function formatBytes(bytes) {
  if (!Number.isFinite(bytes) || bytes <= 0) {
    return ''
  }

  if (bytes < 1024 * 1024) {
    return `${Math.round(bytes / 1024)} KB`
  }

  return `${(bytes / 1024 / 1024).toFixed(1)} MB`
}

async function sha256Hex(data) {
  const digest = await crypto.subtle.digest('SHA-256', data)
  return Array.from(new Uint8Array(digest))
    .map((byte) => byte.toString(16).padStart(2, '0'))
    .join('')
}

function expectedFirmwareHash(firmware) {
  const expectedSize = Number(firmwareManifest.value?.merged_size)
  const expectedHash = String(firmwareManifest.value?.merged_sha256 || '').toLowerCase()
  if (!expectedHash) {
    throw new Error(t('flasher.error.missingHash'))
  }
  if (Number.isFinite(expectedSize) && expectedSize > 0 && firmware.byteLength !== expectedSize) {
    throw new Error(t('flasher.error.sizeMismatch', {
      expected: expectedSize,
      actual: firmware.byteLength,
    }))
  }
  return expectedHash
}

async function fetchFirmware() {
  flashStatus.value = 'downloading'
  appendLog(t('flasher.log.downloading'))

  await resolveFirmwareUrl()
  let response = await fetch(firmwareUrl.value, { cache: 'no-store' })
  if (!response.ok && firmwareFallbackUrl.value) {
    appendLog(t('flasher.log.fallback'))
    response = await fetch(firmwareFallbackUrl.value, { cache: 'no-store' })
  }
  if (!response.ok) {
    throw new Error(t('flasher.error.downloadFailed', { status: response.status }))
  }

  const firmware = new Uint8Array(await response.arrayBuffer())
  // 完整性门禁：manifest 的 sha256/size 之前完全没被消费，链路任一环被篡改都会
  // 直接写入 0x0（含 bootloader/分区表）。校验通过才交给 esptool-js。
  const expectedHash = expectedFirmwareHash(firmware)
  const actualHash = await sha256Hex(firmware)
  if (actualHash !== expectedHash) {
    throw new Error(t('flasher.error.hashMismatch'))
  }
  appendLog(t('flasher.log.verified'))
  firmwareSize.value = formatBytes(firmware.byteLength)
  appendLog(t('flasher.log.downloaded', { size: firmwareSize.value }))
  return firmware
}

async function resolveFirmwareUrl() {
  if (!firmwareManifestUrl) {
    return
  }

  const response = await fetch(firmwareManifestUrl, { cache: 'no-store' })
  if (!response.ok) {
    throw new Error(t('flasher.error.manifestFailed', { status: response.status }))
  }

  const manifest = await response.json()
  firmwareManifest.value = manifest
  if (manifest?.merged_url) {
    firmwareUrl.value = manifest.merged_url
  }
  if (manifest?.merged_url_fallback) {
    firmwareFallbackUrl.value = manifest.merged_url_fallback
  }
}

async function flashFirmware() {
  if (!serialSupported.value) {
    flashStatus.value = 'unsupported'
    return
  }

  let transport

  try {
    flashing.value = true
    flashStatus.value = 'connecting'
    flashProgress.value = 0
    connectedChip.value = ''
    firmwareSize.value = ''
    flashLog.value = []
    appendLog(t('flasher.log.selectPort'))

    const port = await navigator.serial.requestPort()
    transport = new Transport(port, false)
    const loader = new ESPLoader({
      transport,
      baudrate: 460800,
      terminal,
      debugLogging: false,
    })

    appendLog(t('flasher.log.connecting'))
    const chip = await loader.main('default_reset')
    connectedChip.value = chip

    if (!chip.toLowerCase().includes('esp32-s3')) {
      throw new Error(t('flasher.error.wrongChip', { chip }))
    }

    const firmware = await fetchFirmware()

    flashStatus.value = 'flashing'
    appendLog(t('flasher.log.flashing'))
    await loader.writeFlash({
      fileArray: [{ data: firmware, address: 0x0 }],
      flashMode: 'dio',
      flashFreq: '80m',
      flashSize: '8MB',
      eraseAll: false,
      compress: true,
      reportProgress: (_fileIndex, written, total) => {
        flashProgress.value = Math.min(100, Math.round((written / total) * 100))
      },
    })

    flashProgress.value = 100
    flashStatus.value = 'resetting'
    await loader.after('custom_reset', undefined, appResetSequence)
    flashStatus.value = 'done'
    appendLog(t('flasher.log.done'))
  } catch (error) {
    flashStatus.value = error?.name === 'NotFoundError' ? 'idle' : 'error'
    if (error?.name !== 'NotFoundError') {
      appendLog(error?.message || String(error))
    }
  } finally {
    flashing.value = false
    if (transport) {
      try {
        await transport.disconnect()
      } catch {
        // The device may already have reset and closed the stream.
      }
    }
  }
}
</script>

<template>
  <header class="topbar">
    <div class="topbar-inner">
      <a class="brand" href="./" aria-label="VoiceStickPlus">
        <span class="brand-mark" aria-hidden="true"></span>
        <span>VoiceStickPlus</span>
      </a>
      <nav>
        <a href="#/download">{{ t('nav.download') }}</a>
        <a href="#flash">{{ t('nav.flash') }}</a>
        <a :href="githubUrl">{{ t('nav.github') }}</a>
        <button class="language-button" type="button" :aria-label="t('language.label')" @click="toggleLanguage">
          {{ languageLabel }}
        </button>
      </nav>
    </div>
  </header>

  <main>
    <DownloadPage v-if="showDownloads" />

    <template v-else>
    <section class="hero">
      <div class="hero-copy">
        <p class="eyebrow">{{ t('hero.eyebrow') }}</p>
        <h1>{{ t('hero.title') }}</h1>
        <p class="lead">{{ t('hero.lead') }}</p>
        <div class="actions">
          <a class="button primary mac" :href="heroMacUrl">{{ t('hero.downloadMac') }}</a>
          <a class="button primary windows" :href="heroWindowsUrl">{{ t('hero.downloadWindows') }}</a>
        </div>
      </div>
      <div class="product-visual" :aria-label="t('hero.imageAlt')">
        <img class="product-photo" :src="productPhoto" :alt="t('hero.imageAlt')">
      </div>
    </section>

    <section class="features" :aria-label="t('features.label')">
      <div class="section-inner features-grid">
        <article>
          <h2>{{ t('features.ble.title') }}</h2>
          <p>{{ t('features.ble.body') }}</p>
        </article>
        <article>
          <h2>{{ t('features.model.title') }}</h2>
          <p>{{ t('features.model.body') }}</p>
        </article>
        <article>
          <h2>{{ t('features.feedback.title') }}</h2>
          <p>{{ t('features.feedback.body') }}</p>
        </article>
      </div>
    </section>

    <section class="story">
      <div class="section-inner story-grid">
        <div>
          <p class="eyebrow">{{ t('story.eyebrow') }}</p>
          <h2>{{ t('story.title') }}</h2>
        </div>
        <p>{{ t('story.body') }}</p>
      </div>
    </section>

    <section class="flasher" id="flash">
      <div class="section-inner flasher-grid">
        <div class="flasher-copy">
          <p class="eyebrow">{{ t('flasher.eyebrow') }}</p>
          <h2>{{ t('flasher.title') }}</h2>
          <p>{{ t('flasher.body') }}</p>
          <ol class="flash-steps">
            <li>{{ t('flasher.steps.usb') }}</li>
            <li>{{ t('flasher.steps.boot') }}</li>
            <li>{{ t('flasher.steps.flash') }}</li>
            <li>{{ t('flasher.steps.run') }}</li>
          </ol>
        </div>

        <div class="flasher-panel" aria-live="polite">
          <div class="flasher-meta">
            <span>{{ t(`flasher.status.${flashStatus}`) }}</span>
            <span v-if="connectedChip">{{ connectedChip }}</span>
            <span v-else>{{ t('flasher.meta.target') }}</span>
          </div>

          <div class="progress-track" aria-hidden="true">
            <span :style="{ width: `${flashProgress}%` }"></span>
          </div>

          <div class="flasher-actions">
            <button class="button primary" type="button" :disabled="!canFlash" @click="flashFirmware">
              {{ flashing ? t('flasher.button.flashing') : t('flasher.button.start') }}
            </button>
            <a class="button secondary" :href="firmwareUrl">{{ t('flasher.button.download') }}</a>
          </div>

          <p v-if="!serialSupported" class="browser-warning">{{ t('flasher.unsupported') }}</p>
          <p v-else class="firmware-note">
            {{ firmwareSize ? t('flasher.firmware.ready', { size: firmwareSize }) : t('flasher.firmware.latest') }}
          </p>

          <div class="flash-log">
            <p v-if="flashLog.length === 0">{{ t('flasher.log.empty') }}</p>
            <p v-for="(line, index) in flashLog" :key="`${index}-${line}`">{{ line }}</p>
          </div>
        </div>
      </div>
    </section>

    <section class="download-band" id="download">
      <div class="section-inner download-inner">
        <div>
          <h2>{{ t('download.title') }}</h2>
          <p>{{ t('download.body') }}</p>
        </div>
        <a class="button secondary" href="#/download">{{ t('download.cta') }}</a>
      </div>
    </section>
    </template>
  </main>

  <footer>
    <div class="section-inner footer-inner">
      <span>VoiceStickPlus</span>
      <a href="./appcast.xml">{{ t('footer.appcast') }}</a>
    </div>
  </footer>
</template>
