(function (root) {
  var ok = false;
  try {
    ok = !!(window.CSS && CSS.supports && CSS.supports('translate', '1px')) && new RegExp('\\p{L}', 'u').test('a');
  } catch (e) {
    ok = false;
  }
  if (ok)
    return;
  root.setAttribute('data-old', '');
  document.addEventListener('DOMContentLoaded', function () {
    var line = document.createElement('div');
    line.id = 'old';
    line.className = 'f-sb8';
    line.textContent = 'this browser is too old for WEB UI: it needs Chrome or Edge 104, Firefox 78 or Safari 14.1 (iOS 14.5)';
    document.getElementById('scaler').hidden = true;
    document.body.appendChild(line);
  });
})(document.documentElement);
