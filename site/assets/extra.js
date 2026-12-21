/* Language switch that stays on the same page.
 * Both languages have the same page tree (/... and /ru/...), so switching
 * only swaps the language prefix of the current path. */
document.addEventListener("click", function (ev) {
  var a = ev.target.closest && ev.target.closest("a.md-select__link[hreflang]");
  if (!a) return;
  var links = document.querySelectorAll("a.md-select__link[hreflang]");
  var bases = {};
  links.forEach(function (l) {
    bases[l.getAttribute("hreflang")] = new URL(l.getAttribute("href"), location.href).pathname;
  });
  var langs = Object.keys(bases).sort(function (x, y) { return bases[y].length - bases[x].length; });
  var path = location.pathname, rel = null;
  for (var i = 0; i < langs.length; i++) {
    if (path.indexOf(bases[langs[i]]) === 0) { rel = path.slice(bases[langs[i]].length); break; }
  }
  if (rel === null) return;
  ev.preventDefault();
  location.href = bases[a.getAttribute("hreflang")] + rel + location.hash;
});
