"use strict";
const docs = DOCS.docs;
const groups = DOCS.groups;
const byKey = Object.fromEntries(docs.map(d => [d.key, d]));
const $ = id => document.getElementById(id);
const page = $("page"), chapters = $("chapters"), contents = $("contents"), sidebar = $("sidebar");
const dialog = $("searchDialog"), query = $("query"), results = $("results");
let activeKey = null, headings = [], scrollPending = false, lastFocus = null;

const esc = value => String(value).replace(/[&<>"']/g, c => ({"&":"&amp;","<":"&lt;",">":"&gt;",'"':"&quot;","'":"&#39;"}[c]));
const route = (key, id = "") => "#" + encodeURIComponent(key) + (id ? "/" + encodeURIComponent(id) : "");
const normalise = value => String(value).toLocaleLowerCase();

function buildNavigation() {
  chapters.innerHTML = groups.map(group => {
    const links = group.keys.map(key => {
      const d = byKey[key];
      return `<a class="nav-link" data-key="${esc(key)}" href="${route(key)}">${esc(d.title)}</a>`;
    }).join("");
    return `<details class="nav-group" open><summary>${esc(group.title)}</summary>${links}</details>`;
  }).join("");
}

function chapterNavigation(key) {
  const index = docs.findIndex(d => d.key === key);
  const previous = index > 0 ? docs[index - 1] : null;
  const next = index >= 0 && index + 1 < docs.length ? docs[index + 1] : null;
  return `<nav class="chapter-nav" aria-label="Previous and next chapters">` +
    (previous ? `<a href="${route(previous.key)}" rel="prev"><small>Previous</small>${esc(previous.title)}</a>` : `<span class="empty"></span>`) +
    (next ? `<a href="${route(next.key)}" rel="next"><small>Next</small>${esc(next.title)}</a>` : `<span class="empty"></span>`) + `</nav>`;
}

function renderChapter(key) {
  const d = byKey[key];
  const index = docs.indexOf(d);
  document.title = (key === "home" ? "Overview" : d.title) + " · " + DOCS.title;
  page.classList.toggle("home", key === "home");
  page.innerHTML = `<div class="pagehead"><div class="crumb"><a href="#home">Overview</a> / ${esc(d.group)}</div>` +
    `<h1>${esc(d.title)}</h1><p class="intro">${esc(d.desc)}</p>` +
    `<div class="actions"><button class="action" type="button" data-copy-link="${route(key)}">Copy chapter link</button></div></div>` +
    `<details class="mobile-toc"><summary>On this page</summary><nav id="mobileContents" aria-label="Mobile section contents"></nav></details>` +
    `<div class="body-copy">${d.html}</div>${chapterNavigation(key)}`;
  // Fit is the readable default on narrow screens; the same control still
  // permits natural-size inspection with internal horizontal scrolling.
  page.querySelectorAll(".diagram-toggle").forEach(toggle => { toggle.checked = true; });
  headings = [...page.querySelectorAll(".body-copy h2[id],.body-copy h3[id],.body-copy h4[id]")];
  const toc = headings.map(h => `<a class="toc-link ${h.tagName === "H2" ? "" : "sub"}" data-anchor="${esc(h.id)}" href="${route(key, h.id)}">${esc(h.textContent)}</a>`).join("");
  contents.innerHTML = toc;
  const mobile = $("mobileContents");
  if (mobile) mobile.innerHTML = toc;
  chapters.querySelectorAll("a[data-key]").forEach(a => {
    const selected = a.dataset.key === key;
    a.classList.toggle("active", selected);
    if (selected) {
      a.setAttribute("aria-current", "page");
      const group = a.closest("details");
      if (group) group.open = true;
    } else a.removeAttribute("aria-current");
  });
  sidebar.classList.remove("open");
  $("toggleNav").setAttribute("aria-expanded", "false");
  updateScroll();
}

function decodePart(value) {
  try { return decodeURIComponent(value); } catch { return value; }
}

function showRoute() {
  const parts = location.hash.slice(1).split("/");
  let key = decodePart(parts.shift() || "home");
  let id = decodePart(parts.join("/"));
  if (!byKey[key]) { key = "home"; id = ""; }
  if (activeKey !== key) {
    activeKey = key;
    renderChapter(key);
  }
  requestAnimationFrame(() => {
    const destination = id ? document.getElementById(id) : null;
    if (destination) {
      destination.scrollIntoView({block: "start"});
      let parent = destination.parentElement;
      while (parent) {
        if (parent.tagName === "DETAILS") parent.open = true;
        parent = parent.parentElement;
      }
    } else window.scrollTo(0, 0);
    updateScroll();
    page.focus({preventScroll: true});
  });
}

function updateScroll() {
  if (!headings.length) return;
  let current = headings[0];
  for (const heading of headings) {
    if (heading.getBoundingClientRect().top <= 110) current = heading;
    else break;
  }
  document.querySelectorAll(".toc-link").forEach(a => a.classList.toggle("current", a.dataset.anchor === current.id));
}

async function copyText(text) {
  try {
    if (navigator.clipboard && window.isSecureContext) {
      await navigator.clipboard.writeText(text);
      return true;
    }
  } catch (_) {}
  const textarea = document.createElement("textarea");
  textarea.value = text;
  textarea.setAttribute("readonly", "");
  textarea.style.position = "fixed";
  textarea.style.left = "-9999px";
  document.body.appendChild(textarea);
  textarea.select();
  let copied = false;
  try { copied = document.execCommand("copy"); } catch (_) {}
  textarea.remove();
  return copied;
}

function showCopyResult(button, copied) {
  const original = button.dataset.originalLabel || button.textContent;
  button.dataset.originalLabel = original;
  button.textContent = copied ? "Copied" : "Copy failed";
  setTimeout(() => { button.textContent = original; }, 1400);
}

page.addEventListener("click", async event => {
  const copyButton = event.target.closest(".copy-button");
  if (copyButton) {
    const block = copyButton.closest(".code-block");
    const code = block ? block.querySelector("pre") : null;
    if (code) showCopyResult(copyButton, await copyText(code.innerText));
    return;
  }
  const linkButton = event.target.closest("[data-copy-link]");
  if (linkButton) {
    const url = new URL(linkButton.dataset.copyLink, location.href).href;
    showCopyResult(linkButton, await copyText(url));
  }
});

const searchIndex = docs.flatMap((d, chapterIndex) => d.sections.map((section, sectionIndex) => ({
  ...section,
  key: d.key,
  chapter: d.title,
  group: d.group,
  chapterIndex,
  sectionIndex,
  hay: normalise(d.title + " " + d.group + " " + section.title + " " + section.text)
})));

function openSearch() {
  lastFocus = document.activeElement;
  if (!dialog.open) dialog.showModal();
  query.focus();
  query.select();
  search();
}

function closeSearch() {
  if (dialog.open) dialog.close();
}

function highlight(text, terms) {
  const lower = normalise(text);
  const ranges = [];
  for (const term of terms) {
    let position = lower.indexOf(term);
    while (position >= 0) {
      ranges.push([position, position + term.length]);
      position = lower.indexOf(term, position + term.length);
    }
  }
  if (!ranges.length) return esc(text);
  ranges.sort((a, b) => a[0] - b[0] || a[1] - b[1]);
  const merged = [];
  for (const range of ranges) {
    const last = merged[merged.length - 1];
    if (last && range[0] <= last[1]) last[1] = Math.max(last[1], range[1]);
    else merged.push([...range]);
  }
  let output = "", cursor = 0;
  for (const [start, end] of merged) {
    output += esc(text.slice(cursor, start)) + "<mark>" + esc(text.slice(start, end)) + "</mark>";
    cursor = end;
  }
  return output + esc(text.slice(cursor));
}

function excerpt(text, terms) {
  const lower = normalise(text);
  const positions = terms.map(term => lower.indexOf(term)).filter(position => position >= 0);
  const position = positions.length ? Math.min(...positions) : 0;
  const start = Math.max(0, position - 90);
  const end = Math.min(text.length, Math.max(position + 220, start + 260));
  return (start > 0 ? "…" : "") + text.slice(start, end) + (end < text.length ? "…" : "");
}

function search() {
  const value = query.value.trim();
  const terms = [...new Set(normalise(value).split(/\s+/).filter(Boolean))];
  if (!terms.length) {
    $("searchInfo").textContent = "Search every public chapter, table, code identifier and diagram label.";
    results.innerHTML = '<div class="empty">Examples: FEL, FP16, buffer ownership, i915, PipeWire, delivered FPS, Vulkan decode, HDR switching, flight recorder.</div>';
    return;
  }
  const phrase = normalise(value);
  const hits = searchIndex.filter(section => terms.every(term => section.hay.includes(term))).map(section => {
    let score = 0;
    if (normalise(section.title).includes(phrase)) score += 8;
    if (normalise(section.chapter).includes(phrase)) score += 4;
    if (section.hay.includes(phrase)) score += 2;
    for (const term of terms) if (normalise(section.title).includes(term)) score += 1;
    return {section, score};
  }).sort((a, b) => b.score - a.score || a.section.chapterIndex - b.section.chapterIndex || a.section.sectionIndex - b.section.sectionIndex);
  $("searchInfo").textContent = hits.length + " matching section" + (hits.length === 1 ? "" : "s") + (hits.length > 50 ? " · showing first 50" : "");
  results.innerHTML = hits.length ? hits.slice(0, 50).map(({section}) => {
    const snippet = excerpt(section.text, terms);
    return `<a class="result" href="${esc(section.route)}"><span class="chapter">${esc(section.group)} · ${esc(section.chapter)}</span>` +
      `<strong>${highlight(section.title, terms)}</strong><div class="snippet">${highlight(snippet, terms)}</div>` +
      `<div class="route">${esc(section.route)}</div></a>`;
  }).join("") : '<div class="empty">No public section matches all search terms.</div>';
}

$("openSearch").addEventListener("click", openSearch);
$("closeSearch").addEventListener("click", closeSearch);
dialog.addEventListener("close", () => { if (lastFocus) lastFocus.focus({preventScroll: true}); });
dialog.addEventListener("click", event => { if (event.target === dialog) closeSearch(); });
query.addEventListener("input", search);
query.addEventListener("keydown", event => {
  if (event.key === "Enter") {
    const first = results.querySelector("a.result");
    if (first) {
      event.preventDefault();
      location.hash = first.getAttribute("href");
      closeSearch();
    }
  }
});
results.addEventListener("click", event => { if (event.target.closest("a.result")) closeSearch(); });
document.addEventListener("keydown", event => {
  if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "k") {
    event.preventDefault();
    openSearch();
  }
});
$("toggleNav").addEventListener("click", () => {
  const open = sidebar.classList.toggle("open");
  $("toggleNav").setAttribute("aria-expanded", String(open));
});
window.addEventListener("hashchange", showRoute);
window.addEventListener("scroll", () => {
  if (!scrollPending) {
    scrollPending = true;
    requestAnimationFrame(() => { updateScroll(); scrollPending = false; });
  }
}, {passive: true});

buildNavigation();
if (!location.hash) {
  try { history.replaceState(null, "", "#home"); } catch (_) { location.hash = "#home"; }
}
showRoute();
