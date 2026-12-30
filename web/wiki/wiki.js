// ArkEPass RTOS Official Wiki — PRTS Tactical Dark Terminal Frontend
// Pure zero-dependency ES module: safe XSS-proof Markdown renderer, full-text search,
// hash routing (#Slug and #Slug#anchor), sticky TOC scrollspy, and copy-code feedback.

const state = {
  data: null,
  orderedPages: [],
  knownSlugs: new Set(),
  currentSlug: '',
  searchActiveIdx: -1,
  searchHits: [],
  tocObserver: null,
  toastTimer: null,
};

const $ = (id) => (typeof document !== 'undefined' ? document.getElementById(id) : null);

export function escapeHtml(raw) {
  return String(raw ?? '')
    .replace(/&/g, '&amp;')
    .replace(/</g, '&lt;')
    .replace(/>/g, '&gt;')
    .replace(/"/g, '&quot;')
    .replace(/'/g, '&#39;');
}

export function slugifyHeading(text) {
  const cleaned = String(text || '')
    .replace(/`([^`]*)`/g, '$1')
    .replace(/\[([^\]]+)\]\([^)]+\)/g, '$1')
    .replace(/[*_~]/g, '')
    .trim()
    .toLowerCase()
    .replace(/[^\p{L}\p{N}\s-]/gu, '')
    .replace(/\s+/g, '-')
    .replace(/-+/g, '-')
    .replace(/^-|-$/g, '');
  return cleaned || 'section';
}

function sanitizeUrl(rawUrl) {
  const u = String(rawUrl || '').trim();
  if (!u) return '';
  if (/^(javascript|vbscript|data):/i.test(u)) return '';
  return u;
}

function rewriteHref(rawHref, knownSlugs, currentSlug) {
  const href = sanitizeUrl(rawHref);
  if (!href) return { href: '#', external: false };
  if (/^https?:\/\//i.test(href) || /^mailto:/i.test(href)) {
    return { href, external: true };
  }
  if (href.startsWith('#')) {
    const anchor = href.slice(1);
    return { href: `#${encodeURIComponent(currentSlug || 'Home')}#${encodeURIComponent(anchor)}`, external: false };
  }
  const m = href.match(/^(?:\.\/)?([A-Za-z0-9._-]+?)(?:\.md)?(?:#([^#\s]+))?$/);
  if (m) {
    const targetSlug = m[1];
    const anchor = m[2] || '';
    if (knownSlugs && knownSlugs.has(targetSlug)) {
      const hash = anchor
        ? `#${encodeURIComponent(targetSlug)}#${encodeURIComponent(anchor)}`
        : `#${encodeURIComponent(targetSlug)}`;
      return { href: hash, external: false };
    }
  }
  return { href, external: false };
}

function renderInline(raw, knownSlugs, currentSlug) {
  const placeholders = [];
  const stash = (html) => {
    const idx = placeholders.length;
    placeholders.push(html);
    return `\u0000PH${idx}\u0000`;
  };

  // 1. Protect inline code spans first so inner markdown/HTML is untouched & strictly escaped
  let txt = String(raw || '').replace(/`([^`]+)`/g, (_, code) => stash(`<code>${escapeHtml(code)}</code>`));

  // 2. Escape remaining raw HTML completely (strict XSS prevention)
  txt = escapeHtml(txt);

  // 3. Images: ![alt](src)
  txt = txt.replace(/!\[([^\]]*)\]\(([^)\s]+)(?:\s+&quot;[^&]*&quot;)?\)/g, (_, alt, src) => {
    const safeSrc = sanitizeUrl(src);
    if (!safeSrc) return alt;
    return stash(`<img src="${escapeHtml(safeSrc)}" alt="${alt}" loading="lazy">`);
  });

  // 4. Links: [label](href)
  txt = txt.replace(/\[([^\]]+)\]\(([^)\s]+)\)/g, (_, label, rawHref) => {
    const unescapedHref = rawHref.replace(/&amp;/g, '&');
    const resolved = rewriteHref(unescapedHref, knownSlugs, currentSlug);
    const extra = resolved.external ? ' target="_blank" rel="noopener"' : '';
    return stash(`<a href="${escapeHtml(resolved.href)}"${extra}>${label}</a>`);
  });

  // 5. Bold, italic, strikethrough
  txt = txt.replace(/\*\*([^*\n]+?)\*\*/g, '<strong>$1</strong>');
  txt = txt.replace(/__([^_\n]+?)__/g, '<strong>$1</strong>');
  txt = txt.replace(/~~([^~\n]+?)~~/g, '<del>$1</del>');
  txt = txt.replace(/(^|[^\w*])\*([^*\n]+?)\*(?!\*)/g, '$1<em>$2</em>');

  // 6. Restore stashed inline code / links / images (multiple passes for links containing bold/code)
  for (let pass = 0; pass < 3; pass++) {
    if (!txt.includes('\u0000PH')) break;
    txt = txt.replace(/\u0000PH(\d+)\u0000/g, (_, i) => placeholders[Number(i)] || '');
  }
  return txt;
}

function splitTableRow(line) {
  let s = line.trim();
  if (s.startsWith('|')) s = s.slice(1);
  if (s.endsWith('|')) s = s.slice(0, -1);
  const cells = [];
  let cur = '';
  let inCode = false;
  for (let i = 0; i < s.length; i++) {
    const ch = s[i];
    if (ch === '\\' && i + 1 < s.length && s[i + 1] === '|') {
      cur += '|';
      i++;
      continue;
    }
    if (ch === '`') inCode = !inCode;
    if (ch === '|' && !inCode) {
      cells.push(cur.trim());
      cur = '';
    } else {
      cur += ch;
    }
  }
  cells.push(cur.trim());
  return cells;
}

function parseTableAlignments(sepLine) {
  const cells = splitTableRow(sepLine);
  if (cells.length === 0) return null;
  const aligns = [];
  for (const c of cells) {
    if (!/^:?-{3,}:?$/.test(c)) return null;
    if (c.startsWith(':') && c.endsWith(':')) aligns.push('center');
    else if (c.endsWith(':')) aligns.push('right');
    else aligns.push('left');
  }
  return aligns;
}

const ALERT_META = {
  TIP: { cls: 'alert-tip', label: 'TIP // 提示' },
  NOTE: { cls: 'alert-note', label: 'NOTE // 说明' },
  IMPORTANT: { cls: 'alert-important', label: 'IMPORTANT // 重要' },
  WARNING: { cls: 'alert-warning', label: 'WARNING // 警告' },
  CAUTION: { cls: 'alert-caution', label: 'CAUTION // 注意' },
};

export function renderMarkdown(markdown, knownSlugs = new Set(), currentSlug = 'Home') {
  const lines = String(markdown || '').replace(/\r\n?/g, '\n').split('\n');
  const headings = [];
  const usedIds = new Map();

  const allocHeadingId = (text) => {
    const base = slugifyHeading(text);
    const count = usedIds.get(base) || 0;
    usedIds.set(base, count + 1);
    return count === 0 ? base : `${base}-${count}`;
  };

  const renderBlocks = (srcLines) => {
    const out = [];
    let i = 0;

    while (i < srcLines.length) {
      const line = srcLines[i];
      const trimmed = line.trim();

      if (!trimmed) {
        i++;
        continue;
      }

      // 1. Fenced code block (``` or ~~~)
      const fenceMatch = line.match(/^\s*(```+|~~~+)\s*([A-Za-z0-9_+-]*)\s*$/);
      if (fenceMatch) {
        const marker = fenceMatch[1];
        const lang = fenceMatch[2] || 'text';
        const codeLines = [];
        i++;
        while (i < srcLines.length) {
          if (new RegExp(`^\\s*${marker[0]}{${marker.length},}\\s*$`).test(srcLines[i])) {
            i++;
            break;
          }
          codeLines.push(srcLines[i]);
          i++;
        }
        const rawCode = codeLines.join('\n');
        out.push(
          `<div class="md-code-block">` +
            `<div class="md-code-hdr">` +
              `<span class="md-code-lang">${escapeHtml(lang)}</span>` +
              `<button type="button" class="md-code-copy" data-copy-code="1">复制</button>` +
            `</div>` +
            `<pre><code>${escapeHtml(rawCode)}</code></pre>` +
          `</div>`
        );
        continue;
      }

      // 2. Safe <details><summary>...</summary>...</details> collapsible block
      if (/^<details(?:\s+open)?\s*>$/i.test(trimmed)) {
        const isOpen = /\bopen\b/i.test(trimmed);
        let summaryText = '展开详情';
        const innerLines = [];
        i++;
        while (i < srcLines.length) {
          const curTrim = srcLines[i].trim();
          if (/^<\/details>$/i.test(curTrim)) {
            i++;
            break;
          }
          const sm = curTrim.match(/^<summary>(.*)<\/summary>$/i);
          if (sm) {
            summaryText = sm[1].replace(/<code>([^<]+)<\/code>/gi, '`$1`').replace(/<[^>]+>/g, '');
          } else {
            innerLines.push(srcLines[i]);
          }
          i++;
        }
        out.push(
          `<details class="md-details"${isOpen ? ' open' : ''}>` +
            `<summary>${renderInline(summaryText, knownSlugs, currentSlug)}</summary>` +
            `<div class="md-details-body">${renderBlocks(innerLines)}</div>` +
          `</details>`
        );
        continue;
      }

      // 3. Safe <sub>...</sub> footnote line
      const subMatch = trimmed.match(/^<sub>(.*)<\/sub>$/i);
      if (subMatch) {
        const cleanSub = subMatch[1].replace(/<code>([^<]+)<\/code>/gi, '`$1`').replace(/<[^>]+>/g, '');
        out.push(`<p class="md-sub">${renderInline(cleanSub, knownSlugs, currentSlug)}</p>`);
        i++;
        continue;
      }

      // 4. Horizontal rule
      if (/^\s*(?:-{3,}|\*{3,}|_{3,})\s*$/.test(line)) {
        out.push('<hr>');
        i++;
        continue;
      }

      // 5. Headings h1..h4
      const hMatch = line.match(/^\s*(#{1,4})\s+(.+?)\s*#*\s*$/);
      if (hMatch) {
        const level = hMatch[1].length;
        const rawText = hMatch[2].trim();
        const id = allocHeadingId(rawText);
        const plainText = rawText
          .replace(/`([^`]*)`/g, '$1')
          .replace(/\[([^\]]+)\]\([^)]+\)/g, '$1')
          .replace(/[*_~]/g, '')
          .trim();
        headings.push({ level, id, text: plainText });
        out.push(
          `<h${level} id="${escapeHtml(id)}">` +
            `${renderInline(rawText, knownSlugs, currentSlug)}` +
            `<button type="button" class="md-anchor" data-copy-anchor="${escapeHtml(id)}" title="复制本节链接">#</button>` +
          `</h${level}>`
        );
        i++;
        continue;
      }

      // 6. Blockquote / GitHub Alert
      if (/^\s*>/.test(line)) {
        const quoteLines = [];
        while (i < srcLines.length && /^\s*>/.test(srcLines[i])) {
          quoteLines.push(srcLines[i].replace(/^\s*>\s?/, ''));
          i++;
        }
        const firstLine = (quoteLines[0] || '').trim();
        const alertMatch = firstLine.match(/^\[!(TIP|NOTE|IMPORTANT|WARNING|CAUTION)\]$/i);
        if (alertMatch) {
          const key = alertMatch[1].toUpperCase();
          const meta = ALERT_META[key] || ALERT_META.NOTE;
          const bodyHtml = renderBlocks(quoteLines.slice(1));
          out.push(
            `<div class="md-alert ${meta.cls}">` +
              `<div class="md-alert-title">${meta.label}</div>` +
              `<div class="md-alert-body">${bodyHtml}</div>` +
            `</div>`
          );
        } else {
          out.push(`<blockquote>${renderBlocks(quoteLines)}</blockquote>`);
        }
        continue;
      }

      // 7. GFM Table
      if (line.includes('|') && i + 1 < srcLines.length) {
        const aligns = parseTableAlignments(srcLines[i + 1]);
        if (aligns) {
          const headers = splitTableRow(line);
          i += 2;
          const rows = [];
          while (i < srcLines.length && srcLines[i].trim() && srcLines[i].includes('|')) {
            rows.push(splitTableRow(srcLines[i]));
            i++;
          }
          const thHtml = headers
            .map((h, idx) => `<th style="text-align:${aligns[idx] || 'left'}">${renderInline(h, knownSlugs, currentSlug)}</th>`)
            .join('');
          const trHtml = rows
            .map((r) => {
              const cols = headers
                .map((_, idx) => `<td style="text-align:${aligns[idx] || 'left'}">${renderInline(r[idx] || '', knownSlugs, currentSlug)}</td>`)
                .join('');
              return `<tr>${cols}</tr>`;
            })
            .join('');
          out.push(
            `<div class="md-table-wrap"><table class="md-table"><thead><tr>${thHtml}</tr></thead><tbody>${trHtml}</tbody></table></div>`
          );
          continue;
        }
      }

      // 8. Unordered / Ordered / Task List
      const listStart = line.match(/^(\s*)([-*+]|\d+\.)\s+(.*)$/);
      if (listStart) {
        const baseIndent = listStart[1].length;
        const ordered = /\d+\./.test(listStart[2]);
        const tag = ordered ? 'ol' : 'ul';
        const itemsHtml = [];

        while (i < srcLines.length) {
          const cur = srcLines[i];
          if (!cur.trim()) {
            // Blank line ends list unless next non-empty line continues same list level
            if (i + 1 < srcLines.length && new RegExp(`^\\s{0,${baseIndent}}(?:[-*+]|\\d+\\.)\\s+`).test(srcLines[i + 1])) {
              i++;
              continue;
            }
            break;
          }
          const lm = cur.match(/^(\s*)([-*+]|\d+\.)\s+(.*)$/);
          if (!lm || lm[1].length < baseIndent) break;
          if (lm[1].length > baseIndent) {
            // Nested sub-list attached to previous item
            const subLines = [];
            while (i < srcLines.length && (srcLines[i].match(/^(\s*)/)[1].length > baseIndent || !srcLines[i].trim())) {
              if (!srcLines[i].trim() && (i + 1 >= srcLines.length || srcLines[i + 1].match(/^(\s*)/)[1].length <= baseIndent)) {
                break;
              }
              subLines.push(srcLines[i]);
              i++;
            }
            if (itemsHtml.length > 0) {
              itemsHtml[itemsHtml.length - 1] = itemsHtml[itemsHtml.length - 1].replace(
                /<\/li>$/,
                `${renderBlocks(subLines)}</li>`
              );
            }
            continue;
          }
          const itemOrdered = /\d+\./.test(lm[2]);
          if (itemOrdered !== ordered) break;

          let itemText = lm[3];
          i++;
          // Continuation lines indented deeper than current bullet (excluding nested lists)
          while (i < srcLines.length && srcLines[i].trim() && !/^\s*(?:[-*+]|\d+\.)\s+/.test(srcLines[i]) && /^\s{2,}/.test(srcLines[i])) {
            itemText += ' ' + srcLines[i].trim();
            i++;
          }

          const taskMatch = !ordered ? itemText.match(/^\[( |x|X)\]\s+(.*)$/) : null;
          if (taskMatch) {
            const checked = taskMatch[1].toLowerCase() === 'x';
            itemsHtml.push(
              `<li class="md-task-item"><span class="md-task-box" aria-hidden="true">${checked ? '[x]' : '[ ]'}</span><span>${renderInline(taskMatch[2], knownSlugs, currentSlug)}</span></li>`
            );
          } else {
            itemsHtml.push(`<li>${renderInline(itemText, knownSlugs, currentSlug)}</li>`);
          }
        }
        out.push(`<${tag}>${itemsHtml.join('')}</${tag}>`);
        continue;
      }

      // 9. Paragraph
      const paraLines = [];
      while (i < srcLines.length) {
        const cur = srcLines[i];
        const t = cur.trim();
        if (
          !t ||
          /^\s*(?:```+|~~~+)/.test(cur) ||
          /^\s*#{1,4}\s+/.test(cur) ||
          /^\s*>/.test(cur) ||
          /^\s*(?:-{3,}|\*{3,}|_{3,})\s*$/.test(cur) ||
          /^\s*(?:[-*+]|\d+\.)\s+/.test(cur) ||
          /^<details(?:\s+open)?\s*>$/i.test(t) ||
          /^<sub>.*<\/sub>$/i.test(t) ||
          (cur.includes('|') && i + 1 < srcLines.length && parseTableAlignments(srcLines[i + 1]))
        ) {
          break;
        }
        paraLines.push(t);
        i++;
      }
      if (paraLines.length > 0) {
        out.push(`<p>${renderInline(paraLines.join(' '), knownSlugs, currentSlug)}</p>`);
      } else {
        i++;
      }
    }

    return out.join('\n');
  };

  const html = renderBlocks(lines);
  return { html, headings };
}

function showToast(msg) {
  const el = $('wiki-toast');
  if (!el) return;
  el.textContent = msg;
  el.classList.add('show');
  clearTimeout(state.toastTimer);
  state.toastTimer = setTimeout(() => el.classList.remove('show'), 2200);
}

function copyText(text, successMsg) {
  if (typeof navigator !== 'undefined' && navigator.clipboard && navigator.clipboard.writeText) {
    return navigator.clipboard.writeText(text).then(() => {
      if (successMsg) showToast(successMsg);
      return true;
    }).catch(() => false);
  }
  return Promise.resolve(false);
}

function setDrawerOpen(open) {
  const sb = $('wiki-sidebar');
  const bd = $('wiki-drawer-backdrop');
  const btn = $('btn-wiki-menu');
  if (sb) sb.classList.toggle('open', open);
  if (bd) bd.classList.toggle('open', open);
  if (btn) btn.setAttribute('aria-expanded', open ? 'true' : 'false');
}

function parseHashRoute() {
  const raw = (typeof window !== 'undefined' ? window.location.hash : '').replace(/^#/, '');
  if (!raw) return { slug: '', anchor: '' };
  const idx = raw.indexOf('#');
  if (idx >= 0) {
    return {
      slug: safeDecode(raw.slice(0, idx)),
      anchor: safeDecode(raw.slice(idx + 1)),
    };
  }
  return { slug: safeDecode(raw), anchor: '' };
}

function safeDecode(s) {
  try {
    return decodeURIComponent(s);
  } catch {
    return s;
  }
}

function renderSidebar() {
  const nav = $('wiki-nav');
  const foot = $('wiki-side-links');
  if (!state.data || !nav) return;

  const groupsHtml = (state.data.groups || []).map((grp, gIdx) => {
    const num = String(gIdx + 1).padStart(2, '0');
    const items = (grp.pages || []).map((p) => {
      const active = p.slug === state.currentSlug ? ' active' : '';
      return `<a class="wiki-nav-link${active}" data-wiki-slug="${escapeHtml(p.slug)}" href="#${encodeURIComponent(p.slug)}">${escapeHtml(p.label)}</a>`;
    }).join('');
    return `<div class="wiki-nav-group"><div class="wiki-nav-group-lbl">${num} // ${escapeHtml(grp.title)}</div>${items}</div>`;
  }).join('');
  nav.innerHTML = groupsHtml;

  if (foot) {
    const extLinks = (state.data.links || []).map((lk) => {
      const url = sanitizeUrl(lk.url);
      if (!url) return '';
      return `<a class="wiki-side-ext-link" href="${escapeHtml(url)}" target="_blank" rel="noopener"><span>${escapeHtml(lk.label)}</span><span aria-hidden="true">↗</span></a>`;
    }).join('');
    foot.innerHTML =
      `<div class="wiki-side-footer-lbl">LINKS // 快捷直达</div>` +
      `<a class="wiki-side-ext-link" href="../"><span>WebUSB 控制台 / 社区投稿</span><span aria-hidden="true">←</span></a>` +
      extLinks;
  }
}

function renderToc(headings) {
  const list = $('wiki-toc-list');
  if (!list) return;
  if (state.tocObserver) {
    state.tocObserver.disconnect();
    state.tocObserver = null;
  }
  const tocItems = headings.filter((h) => h.level === 2 || h.level === 3);
  if (tocItems.length === 0) {
    list.innerHTML = '<li class="wiki-toc-empty">本页无子章节</li>';
    return;
  }
  list.innerHTML = tocItems.map((h, idx) => (
    `<li><a class="wiki-toc-link lvl-${h.level}${idx === 0 ? ' active' : ''}" data-toc-id="${escapeHtml(h.id)}" href="#${encodeURIComponent(state.currentSlug)}#${encodeURIComponent(h.id)}">${escapeHtml(h.text)}</a></li>`
  )).join('');

  if (typeof IntersectionObserver !== 'undefined') {
    const visible = new Set();
    state.tocObserver = new IntersectionObserver((entries) => {
      for (const entry of entries) {
        if (entry.isIntersecting) visible.add(entry.target.id);
        else visible.delete(entry.target.id);
      }
      if (visible.size > 0) {
        const firstVisible = tocItems.find((h) => visible.has(h.id));
        if (firstVisible) setActiveToc(firstVisible.id);
      }
    }, { rootMargin: '-72px 0px -65% 0px', threshold: 0 });

    for (const h of tocItems) {
      const el = document.getElementById(h.id);
      if (el) state.tocObserver.observe(el);
    }
  }
}

function setActiveToc(id) {
  document.querySelectorAll('#wiki-toc-list .wiki-toc-link').forEach((el) => {
    el.classList.toggle('active', el.dataset.tocId === id);
  });
}

function renderPager(slug) {
  const pager = $('wiki-pager');
  if (!pager) return;
  const idx = state.orderedPages.findIndex((p) => p.slug === slug);
  if (idx < 0) {
    pager.innerHTML = '';
    return;
  }
  const prev = idx > 0 ? state.orderedPages[idx - 1] : null;
  const next = idx + 1 < state.orderedPages.length ? state.orderedPages[idx + 1] : null;
  let html = '';
  if (prev) {
    html += `<a class="wiki-pager-card prev" href="#${encodeURIComponent(prev.slug)}"><span class="wiki-pager-dir">← 上一篇</span><span class="wiki-pager-title">${escapeHtml(prev.label)}</span></a>`;
  }
  if (next) {
    html += `<a class="wiki-pager-card next" href="#${encodeURIComponent(next.slug)}"><span class="wiki-pager-dir">下一篇 →</span><span class="wiki-pager-title">${escapeHtml(next.label)}</span></a>`;
  }
  pager.innerHTML = html;
}

function scrollToAnchor(anchor) {
  if (!anchor) {
    window.scrollTo({ top: 0, behavior: 'auto' });
    return;
  }
  const candidates = [anchor, slugifyHeading(anchor)];
  for (const id of candidates) {
    const el = document.getElementById(id);
    if (el) {
      el.scrollIntoView({ behavior: 'smooth', block: 'start' });
      setActiveToc(id);
      return;
    }
  }
}

function renderPage(slug, anchor = '') {
  if (!state.data || !state.data.pages) return;
  const resolvedSlug = state.data.pages[slug] ? slug : (state.data.default_slug || 'Home');
  const page = state.data.pages[resolvedSlug];
  if (!page) return;

  const pageChanged = state.currentSlug !== resolvedSlug;
  state.currentSlug = resolvedSlug;
  document.title = `${page.title} · PRTS // WIKI`;

  // Update active sidebar link
  document.querySelectorAll('#wiki-nav .wiki-nav-link').forEach((el) => {
    el.classList.toggle('active', el.dataset.wikiSlug === resolvedSlug);
  });

  if (pageChanged) {
    const bc = $('wiki-breadcrumb');
    if (bc) {
      bc.innerHTML = `PRTS // WIKI / ${escapeHtml(page.group || '文档')} / <strong>${escapeHtml(page.title)}</strong>`;
    }
    const meta = $('wiki-meta');
    if (meta) {
      const words = Number(page.word_count) || 0;
      const mins = Math.max(1, Math.round(words / 360));
      meta.textContent = `约 ${words} 字 · 预计阅读 ${mins} 分钟`;
    }

    const { html, headings } = renderMarkdown(page.markdown, state.knownSlugs, resolvedSlug);
    const article = $('wiki-article');
    if (article) article.innerHTML = html;
    renderToc(headings);
    renderPager(resolvedSlug);
  }

  setDrawerOpen(false);
  scrollToAnchor(anchor);
}

// ==================== Full-Text Live Search ====================

function highlightQuery(text, query) {
  const escapedText = escapeHtml(text);
  const q = query.trim();
  if (!q) return escapedText;
  const escapedRe = q.replace(/[.*+?^${}()|[\]\\]/g, '\\$&');
  return escapedText.replace(new RegExp(`(${escapedRe})`, 'gi'), '<mark>$1</mark>');
}

function buildSearchResults(rawQuery) {
  const q = String(rawQuery || '').trim().toLowerCase();
  if (!q || !state.data || !state.data.pages) return [];
  const hits = [];

  for (const item of state.orderedPages) {
    const page = state.data.pages[item.slug];
    if (!page) continue;
    const titleLow = (page.title || '').toLowerCase();
    const body = String(page.markdown || '');
    const bodyLow = body.toLowerCase();
    const titleHit = titleLow.indexOf(q);
    const bodyHit = bodyLow.indexOf(q);
    if (titleHit < 0 && bodyHit < 0) continue;

    let snippet = page.summary || '';
    if (bodyHit >= 0) {
      const start = Math.max(0, bodyHit - 36);
      const end = Math.min(body.length, bodyHit + q.length + 72);
      const slice = body
        .slice(start, end)
        .replace(/\s+/g, ' ')
        .replace(/[#*`>|]/g, '')
        .trim();
      snippet = (start > 0 ? '…' : '') + slice + (end < body.length ? '…' : '');
    }

    // Try matching a specific heading to jump directly to that section
    let matchedAnchor = '';
    for (const line of body.split('\n')) {
      const hm = line.match(/^\s*#{2,3}\s+(.+)$/);
      if (hm && hm[1].toLowerCase().includes(q)) {
        matchedAnchor = slugifyHeading(hm[1]);
        break;
      }
    }

    hits.push({
      slug: page.slug,
      anchor: matchedAnchor,
      title: page.title,
      group: page.group || '文档',
      snippet,
      score: titleHit >= 0 ? 2 : 1,
    });
  }

  hits.sort((a, b) => b.score - a.score);
  return hits.slice(0, 12);
}

function renderSearchDropdown(query) {
  const box = $('wiki-search-results');
  if (!box) return;
  const q = String(query || '').trim();
  if (!q) {
    state.searchHits = [];
    state.searchActiveIdx = -1;
    box.style.display = 'none';
    box.innerHTML = '';
    return;
  }

  const hits = buildSearchResults(q);
  state.searchHits = hits;
  state.searchActiveIdx = hits.length > 0 ? 0 : -1;
  box.style.display = 'flex';

  if (hits.length === 0) {
    box.innerHTML = `<div class="wiki-search-empty">未找到包含「${escapeHtml(q)}」的文档内容</div>`;
    return;
  }

  box.innerHTML = hits.map((h, idx) => (
    `<button type="button" class="wiki-search-item${idx === 0 ? ' active' : ''}" role="option" data-hit-idx="${idx}">` +
      `<div class="wiki-search-item-head">` +
        `<span class="wiki-search-item-title">${highlightQuery(h.title, q)}</span>` +
        `<span class="wiki-search-item-grp">${escapeHtml(h.group)}</span>` +
      `</div>` +
      `<div class="wiki-search-item-snippet">${highlightQuery(h.snippet, q)}</div>` +
    `</button>`
  )).join('');
}

function openSearchHit(idx) {
  const hit = state.searchHits[idx];
  if (!hit) return;
  const targetHash = hit.anchor
    ? `#${encodeURIComponent(hit.slug)}#${encodeURIComponent(hit.anchor)}`
    : `#${encodeURIComponent(hit.slug)}`;
  window.location.hash = targetHash;
  const inp = $('wiki-search');
  if (inp) inp.blur();
  const box = $('wiki-search-results');
  if (box) box.style.display = 'none';
}

function updateSearchHighlight() {
  document.querySelectorAll('#wiki-search-results .wiki-search-item').forEach((el, idx) => {
    el.classList.toggle('active', idx === state.searchActiveIdx);
  });
}

// ==================== Bootstrap ====================

async function initWiki() {
  try {
    const resp = await fetch('./wiki-data.json', { cache: 'no-cache' });
    if (!resp.ok) throw new Error(`HTTP ${resp.status}`);
    const data = await resp.json();
    if (!data || !data.pages) throw new Error('wiki-data.json 格式无效');
    state.data = data;

    state.knownSlugs = new Set(Object.keys(data.pages));
    state.orderedPages = [];
    for (const grp of data.groups || []) {
      for (const p of grp.pages || []) {
        if (data.pages[p.slug]) state.orderedPages.push(p);
      }
    }

    renderSidebar();

    const applyRoute = () => {
      const { slug, anchor } = parseHashRoute();
      renderPage(slug || data.default_slug || 'Home', anchor);
    };
    window.addEventListener('hashchange', applyRoute);
    applyRoute();
  } catch (err) {
    const article = $('wiki-article');
    if (article) {
      article.innerHTML =
        `<div class="md-alert alert-caution">` +
          `<div class="md-alert-title">ERROR // 加载失败</div>` +
          `<div class="md-alert-body"><p>无法加载文档索引（<code>wiki-data.json</code>）：${escapeHtml(err.message)}</p></div>` +
        `</div>`;
    }
  }

  // Event delegation for code copy & heading anchor copy
  const articleEl = $('wiki-article');
  if (articleEl) {
    articleEl.addEventListener('click', (e) => {
      const copyBtn = e.target.closest('[data-copy-code]');
      if (copyBtn) {
        const block = copyBtn.closest('.md-code-block');
        const codeEl = block ? block.querySelector('pre code') : null;
        if (codeEl) {
          void copyText(codeEl.textContent || '', '已复制代码块').then((ok) => {
            if (ok) {
              copyBtn.textContent = '已复制';
              setTimeout(() => { copyBtn.textContent = '复制'; }, 1500);
            }
          });
        }
        return;
      }
      const anchorBtn = e.target.closest('[data-copy-anchor]');
      if (anchorBtn) {
        const id = anchorBtn.dataset.copyAnchor;
        const hash = `#${encodeURIComponent(state.currentSlug)}#${encodeURIComponent(id)}`;
        window.history.replaceState(null, '', hash);
        const fullUrl = `${window.location.origin}${window.location.pathname}${hash}`;
        void copyText(fullUrl, '已复制本节链接');
        setActiveToc(id);
      }
    });
  }

  // Mobile drawer controls
  if ($('btn-wiki-menu')) $('btn-wiki-menu').addEventListener('click', () => setDrawerOpen(true));
  if ($('btn-wiki-drawer-close')) $('btn-wiki-drawer-close').addEventListener('click', () => setDrawerOpen(false));
  if ($('wiki-drawer-backdrop')) $('wiki-drawer-backdrop').addEventListener('click', () => setDrawerOpen(false));

  // Search box interactions
  const searchInp = $('wiki-search');
  const searchBox = $('wiki-search-results');
  if (searchInp) {
    searchInp.addEventListener('input', () => renderSearchDropdown(searchInp.value));
    searchInp.addEventListener('focus', () => {
      if (searchInp.value.trim()) renderSearchDropdown(searchInp.value);
    });
    searchInp.addEventListener('keydown', (e) => {
      if (e.key === 'Escape') {
        if (searchBox) searchBox.style.display = 'none';
        searchInp.blur();
        return;
      }
      if (!state.searchHits.length) return;
      if (e.key === 'ArrowDown') {
        e.preventDefault();
        state.searchActiveIdx = (state.searchActiveIdx + 1) % state.searchHits.length;
        updateSearchHighlight();
      } else if (e.key === 'ArrowUp') {
        e.preventDefault();
        state.searchActiveIdx = (state.searchActiveIdx - 1 + state.searchHits.length) % state.searchHits.length;
        updateSearchHighlight();
      } else if (e.key === 'Enter') {
        e.preventDefault();
        openSearchHit(Math.max(0, state.searchActiveIdx));
      }
    });
  }
  if (searchBox) {
    searchBox.addEventListener('click', (e) => {
      const item = e.target.closest('[data-hit-idx]');
      if (item) openSearchHit(Number(item.dataset.hitIdx));
    });
  }

  document.addEventListener('click', (e) => {
    const wrap = $('wiki-search-wrap');
    if (wrap && !wrap.contains(e.target) && searchBox) {
      searchBox.style.display = 'none';
    }
  });

  // Global keyboard shortcuts: / or Ctrl+K / Cmd+K to focus search; Esc closes drawer
  document.addEventListener('keydown', (e) => {
    if ((e.ctrlKey || e.metaKey) && e.key.toLowerCase() === 'k') {
      e.preventDefault();
      if (searchInp) { searchInp.focus(); searchInp.select(); }
      return;
    }
    if (e.key === '/' && !e.ctrlKey && !e.metaKey && !e.altKey) {
      const tag = (document.activeElement && document.activeElement.tagName || '').toLowerCase();
      if (tag !== 'input' && tag !== 'textarea' && tag !== 'select') {
        e.preventDefault();
        if (searchInp) { searchInp.focus(); searchInp.select(); }
      }
      return;
    }
    if (e.key === 'Escape') {
      setDrawerOpen(false);
    }
  });
}

if (typeof document !== 'undefined') {
  document.addEventListener('DOMContentLoaded', () => {
    void initWiki();
  });
}
