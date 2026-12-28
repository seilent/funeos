const tab = window.opener;
if (tab && tab.funeosMini)
  tab.funeosMini(window);
else
  location.replace('./');
