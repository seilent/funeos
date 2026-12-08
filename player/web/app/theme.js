(function (root) {
  var pick = null;
  var scale = null;
  try {
    pick = window.localStorage.getItem('funeos-web/theme');
    scale = window.localStorage.getItem('funeos-web/scale');
  } catch (e) {
    pick = null;
    scale = null;
  }
  if (pick === 'dark' || pick === 'light')
    root.setAttribute('data-theme', pick);
  if (window.CSS && CSS.supports && CSS.supports('zoom', '2')) {
    var h = window.screen.height;
    var tall = h > 1600 ? 200 : h > 1200 ? 150 : h > 960 ? 125 : 100;
    var wide = 100;
    [125, 150, 175, 200].forEach(function (s) {
      if (window.screen.width * 100 / s >= 1012)
        wide = s;
    });
    var auto = String(Math.min(tall, wide));
    root.setAttribute('data-scale-auto', auto);
    root.setAttribute('data-scale', /^(100|125|150|175|200)$/.test(scale || '') ? scale : auto);
  }
  if (window.innerWidth * 100 / (Number(root.getAttribute('data-scale')) || 100) < 734)
    root.setAttribute('data-form', 'phone');
  if (window.CSS && CSS.supports && CSS.supports('-webkit-touch-callout', 'none'))
    document.querySelector('meta[name="viewport"]').content = 'width=device-width, initial-scale=1, maximum-scale=1';
})(document.documentElement);
