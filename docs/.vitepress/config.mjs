import fs from 'node:fs'
import path from 'node:path'
import { fileURLToPath } from 'node:url'
import { defineConfig } from 'vitepress'

const docs = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '..')
const unlisted = ['archive', 'superpowers', 'node_modules', 'public', '.vitepress']
const repository = 'https://github.com/giulicrenna/rhodesia-lang'
const logo =
  "data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 32 32'%3E%3Crect width='32' height='32' rx='7' fill='%23ffde59'/%3E%3Ctext x='16' y='24' font-family='Georgia,serif' font-size='23' font-weight='bold' text-anchor='middle'%3E%CE%98%3C/text%3E%3C/svg%3E"

// The extension grammar lags behind the lexer, so the missing tokens are added here
function rhodesiaGrammar() {
  const file = path.resolve(docs, '../extension/syntaxes/rhodesia.tmLanguage.json')
  const grammar = JSON.parse(fs.readFileSync(file, 'utf8'))
  const [comments, strings, ...rest] = grammar.patterns
  return {
    ...grammar,
    name: 'rhodesia',
    aliases: ['rho'],
    patterns: [
      comments,
      strings,
      { name: 'keyword.control.rho', match: '\\b(lambda|fn|try|catch|throw|using|as)\\b' },
      {
        name: 'storage.type.rho',
        match: '\\b(int8|int16|int32|uint8|uint16|uint32|uint64|byte|complex|str|map|arr|set|tuple|record|enum|function|null)\\b'
      },
      { name: 'constant.language.rho', match: '\\b(true|false)\\b' },
      ...rest,
      { name: 'entity.name.function.rho', match: '\\b[A-Za-z_]\\w*(?=\\()' }
    ]
  }
}

function page(file) {
  const source = fs.readFileSync(path.join(docs, file), 'utf8')
  const field = (name) => source.match(new RegExp(`^${name}:[ \\t]*(.+?)[ \\t]*$`, 'm'))?.[1]
  return {
    text: field('title') ?? path.basename(file, '.md'),
    link: '/' + file.replace(/index\.md$/, '').replace(/\.md$/, ''),
    order: Number(field('nav_order') ?? 99)
  }
}

function byOrder(a, b) {
  return a.order - b.order || a.text.localeCompare(b.text)
}

function pagesIn(directory) {
  return fs
    .readdirSync(path.join(docs, directory))
    .filter((name) => name.endsWith('.md') && name !== 'index.md')
    .map((name) => page(path.posix.join(directory, name)))
    .sort(byOrder)
}

function sidebar() {
  const entries = pagesIn('')
  for (const entry of fs.readdirSync(docs, { withFileTypes: true })) {
    if (!entry.isDirectory() || unlisted.includes(entry.name)) continue
    const index = `${entry.name}/index.md`
    if (fs.existsSync(path.join(docs, index))) {
      entries.push({ ...page(index), collapsed: true, items: pagesIn(entry.name) })
    } else {
      entries.push(...pagesIn(entry.name))
    }
  }
  return entries.sort(byOrder)
}

export default defineConfig({
  lang: 'en-US',
  title: 'Rhodesia',
  description:
    'Official documentation for Rhodesia, a strongly-typed imperative language for data science and numerical computing.',
  base: '/rhodesia-lang/',
  // Legacy and design notes point at repository files that are not part of the site
  ignoreDeadLinks: [/include\//, /README$/],
  appearance: 'force-dark',
  head: [
    ['link', { rel: 'icon', href: logo }],
    [
      'script',
      {},
      "if (localStorage.getItem('rho-sidebar-hidden') === '1') document.documentElement.classList.add('sidebar-hidden')"
    ]
  ],
  markdown: {
    languages: [rhodesiaGrammar()],
    config(md) {
      // Inline code such as `{{` must not be read as a Vue interpolation
      const inlineCode = md.renderer.rules.code_inline
      md.renderer.rules.code_inline = (tokens, index, ...rest) => {
        tokens[index].attrSet('v-pre', '')
        return inlineCode(tokens, index, ...rest)
      }
    }
  },
  themeConfig: {
    logo,
    nav: [
      { text: 'Get Started', link: '/getting-started' },
      { text: 'Language', link: '/language/' },
      { text: 'Standard Library', link: '/standard-library/' },
      { text: 'Examples', link: '/examples/' }
    ],
    sidebar: sidebar(),
    outline: [2, 3],
    socialLinks: [{ icon: 'github', link: repository }],
    search: {
      provider: 'local',
      options: {
        _render(source, env, md) {
          return /^(archive|superpowers)\//.test(env.relativePath) ? '' : md.render(source, env)
        }
      }
    },
    footer: {
      message: 'MIT License',
      copyright: '© 2025 Rhodesia Language Project'
    }
  }
})
