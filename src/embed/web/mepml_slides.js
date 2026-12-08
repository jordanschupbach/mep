
(function () {
  var slides = Array.prototype.slice.call(document.querySelectorAll('.deck > .slide'));
  var bar = document.querySelector('.progress');
  var prev = document.querySelector('.nav .prev'), next = document.querySelector('.nav .next');
  var count = document.querySelector('.nav .count');
  var cur = 0;
  // A slide that is not the one showing has no layout (display: none), so
  // it is shown, unseen, for as long as it takes to measure it -- or only
  // the slide on screen at load time would ever be fitted.
  function fitBody(s) {
    var b = s.querySelector('.slide-body');
    if (!b) return;
    var hidden = !s.classList.contains('current');
    if (hidden) s.classList.toggle('measuring', true);
    b.style.transform = ''; b.style.width = '';
    var avail = b.clientHeight, need = b.scrollHeight;
    if (need > avail + 1 && avail > 0) {
      var k = Math.max(0.35, avail / need);
      b.style.transform = 'scale(' + k + ')';
      b.style.width = (100 / k) + '%';
    }
    if (hidden) s.classList.toggle('measuring', false);
  }
  function fit() {
    var k = Math.min(window.innerWidth / 1280, window.innerHeight / 720);
    document.documentElement.style.setProperty('--scale', k);
    slides.forEach(fitBody);
  }
  function show(i) {
    cur = Math.max(0, Math.min(slides.length - 1, i));
    slides.forEach(function (s, j) { s.classList.toggle('current', j === cur); });
    if (bar) bar.style.width = (slides.length > 1 ? 100 * cur / (slides.length - 1) : 100) + '%';
    if (prev) prev.disabled = cur === 0;
    if (next) next.disabled = cur === slides.length - 1;
    if (count) count.textContent = (cur + 1) + ' / ' + slides.length;
    if (history.replaceState) history.replaceState(null, '', '#' + (cur + 1));
    // (Fitting is a nicety: a viewer that cannot measure must still step.)
    try { fitBody(slides[cur]); } catch (err) {}
  }
  document.addEventListener('keydown', function (e) {
    if (e.altKey || e.ctrlKey || e.metaKey) return;
    var k = e.key;
    if (k === 'ArrowRight' || k === 'ArrowDown' || k === 'PageDown' || k === ' ' || k === 'n' || k === 'l' || k === '>') show(cur + 1);
    else if (k === 'ArrowLeft' || k === 'ArrowUp' || k === 'PageUp' || k === 'Backspace' || k === 'p' || k === 'h' || k === '<') show(cur - 1);
    else if (k === 'Home') show(0);
    else if (k === 'End') show(slides.length - 1);
    else if (k === 'f' && document.documentElement.requestFullscreen) document.documentElement.requestFullscreen();
    else return;
    e.preventDefault();
  });
  // The buttons in the bottom strip, which shows itself while the mouse
  // is over it; a click leaves no focus behind, so Space still steps.
  function step(d) { return function (e) { show(cur + d); e.currentTarget.blur(); }; }
  if (prev) prev.addEventListener('click', step(-1));
  if (next) next.addEventListener('click', step(1));
  document.addEventListener('click', function (e) {
    if (typeof e.clientX !== 'number' || e.target.closest('a, button, input, select, textarea, video, audio, .nav')) return;
    show(e.clientX > window.innerWidth / 2 ? cur + 1 : cur - 1);
  });
  var x0 = null;
  document.addEventListener('touchstart', function (e) { x0 = e.touches[0].clientX; }, {passive: true});
  document.addEventListener('touchend', function (e) {
    if (x0 === null) return;
    var dx = e.changedTouches[0].clientX - x0;
    if (Math.abs(dx) > 40) show(dx < 0 ? cur + 1 : cur - 1);
    x0 = null;
  });
  window.addEventListener('resize', fit);
  window.addEventListener('load', fit);
  // (A printed slide is the same 1280x720 as a shown one, so the fit
  // made for the screen is the fit for the page.)
  if (document.fonts && document.fonts.ready) document.fonts.ready.then(fit);
  Array.prototype.forEach.call(document.querySelectorAll('.slide-body img'), function (im) {
    if (!im.complete) im.addEventListener('load', function () { fitBody(im.closest('.slide')); });
  });
  if (window.MathJax && MathJax.startup && MathJax.startup.promise) MathJax.startup.promise.then(fit);
  else window.MathJax = Object.assign(window.MathJax || {}, {startup: {pageReady: function () { return MathJax.startup.defaultPageReady().then(fit); }}});
  fit();
  show((parseInt(location.hash.slice(1), 10) || 1) - 1);
})();
