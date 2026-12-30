/*
 * // Copyright (c) 2026 Alice-Trade Inc.
 * // SPDX-License-Identifier: GPL-3.0-or-later
 */

import { defineConfig } from 'vitepress'

const MainConfig = defineConfig({
    title: "DALI2MQTT",
    base: '/dali2mqtt/',
    cleanUrls: true,
    description: "DALI to MQTT Bridge Firmware for ESP platform",
    head: [
        [
            'link',
            {
                rel: 'icon',
                type: 'image/svg+xml',
                href: "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'%3E%3Crect width='32' height='32' rx='8' fill='%2318181b'/%3E%3Cpath d='M15 6.05A10 10 0 0 0 15 25.95Z' fill='%23fff'/%3E%3Crect x='17.4' y='8.2' width='6' height='3.6' rx='1.8' fill='%23fff' opacity='.8'/%3E%3Crect x='17.4' y='14.2' width='8.6' height='3.6' rx='1.8' fill='%23fff' opacity='.8'/%3E%3Crect x='17.4' y='20.2' width='6' height='3.6' rx='1.8' fill='%23fff' opacity='.8'/%3E%3C/svg%3E",
            },
        ],
    ],
    vue: {
        template: {
            compilerOptions: {
                isCustomElement: (tag) => tag.startsWith('esp-web-'),
            },
        },
    },
    markdown: {
        config(md) {
            const fence = md.renderer.rules.fence!
            md.renderer.rules.fence = (tokens, idx, options, env, self) => {
                const token = tokens[idx]
                if (token.info.trim() === 'mermaid') {
                    return `<Mermaid code="${encodeURIComponent(token.content)}" />`
                }
                return fence(tokens, idx, options, env, self)
            }
        },
    },
    vite: {
        optimizeDeps: {
            include: ['mermaid'],
        },
    },
    themeConfig: {
        logo: {
            light: '/logo-light.svg',
            dark: '/logo-dark.svg',
            alt: 'Dali2MQTT',
        },
        nav: [
            { text: 'Home', link: '/' },
            { text: 'Guide', link: '/guide/getting-started' },
            { text: 'API Reference', link: '/api/mqtt' },
            { text: 'JS SDK', link: '/dalimqx/' },
            { text: 'Releases', link: 'https://github.com/alice-trade/dali2mqtt/releases' },
            { text: 'Web Flash', link: '/flasher' },
        ],

        sidebar: {
            '/guide/': [
                {
                    text: 'Introduction',
                    items: [
                        { text: 'Getting Started', link: '/guide/getting-started' },
                    ]
                },
                {
                    text: 'Configuration',
                    items: [
                        { text: 'Network & MQTT', link: '/guide/configuration' },
                        { text: 'DALI Setup', link: '/guide/dali-setup' },
                        { text: 'Home Assistant', link: '/guide/home-assistant' }
                    ]
                }
            ],
            '/api/': [
                {
                    text: 'Reference',
                    items: [
                        { text: 'MQTT Topics', link: '/api/mqtt' },
                        { text: 'HTTP API', link: '/api/http' }
                    ]
                }
            ],
            '/dalimqx/': [
                {
                    text: 'JS SDK',
                    items: [
                        { text: 'Usage Guide', link: '/dalimqx/' },
                        { text: 'API Reference', link: '/dalimqx/api-reference' },
                    ]
                }
            ]
        },

        socialLinks: [
            { icon: 'github', link: 'https://github.com/alice-trade/dali2mqtt' }
        ],

        footer: {
            message: 'Released under GNU GPL v3 License.',
            copyright: 'Copyright © 2025-2026 Dali2MQTT Project, Alice-Trade Inc.'
        }
    }
});

export default MainConfig

