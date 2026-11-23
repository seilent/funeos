(function (root) {
  var pick = null;
  try {
    pick = window.localStorage.getItem('funeos-web/theme');
  } catch (e) {
    pick = null;
  }
  if (pick === 'dark' || pick === 'light')
    root.setAttribute('data-theme', pick);
})(document.documentElement);
