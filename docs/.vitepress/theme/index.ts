/*
 * Copyright (c) 2026 Alice-Trade Inc.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

import DefaultTheme from 'vitepress/theme'
import type { Theme } from 'vitepress'
import Mermaid from './Mermaid.vue'
import EspFlasher from './EspFlasher.vue'

export default {
    extends: DefaultTheme,
    enhanceApp({ app }) {
        app.component('Mermaid', Mermaid)
        app.component('EspFlasher', EspFlasher)
    },
} satisfies Theme