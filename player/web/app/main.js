import { App } from './app.js';

if (!document.documentElement.hasAttribute('data-old'))
  new App().start();
