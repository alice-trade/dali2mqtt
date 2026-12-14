/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import { createApp } from 'vue'
import './styles/tokens.css'
import './styles/base.css'
import { initTheme } from './composables/useTheme'
import App from './App.vue'

initTheme()
createApp(App).mount('#app')
