// QR codes for a phone (qr.js): Settings → About's project page and compatibility report form, and
// Settings → General → Language's translation correction form (with the active language and Home+ version filled in).
// The addresses are written here and nowhere else: a caller names one of them, and nothing it sends is ever encoded.
'use strict';

const qr = require('./qr');

const PROJECT = 'https://github.com/pbalazaar/home-plus';

module.exports = function createAbout({ version, language }) {
  const links = {
    project: PROJECT,
    // .github/ISSUE_TEMPLATE/compatibility.yml: GitHub fills a form's field from a query parameter named for
    // its id, so "Home+ version" comes filled in
    report: `${PROJECT}/issues/new?template=compatibility.yml&version=${encodeURIComponent(version)}`
  };

  // the code for one of them, as a PNG; null for any other name (the names every object has, too)
  function qrPng(name) {
    if (name === 'translation') {
      const tag = typeof language === 'function' ? language() : 'en';
      return qr.png(`${PROJECT}/issues/new?template=translation.yml&language=${encodeURIComponent(tag)}&version=${encodeURIComponent(version)}`, 10);
    }
    return Object.prototype.hasOwnProperty.call(links, name) ? qr.png(links[name], 10) : null;
  }

  return { qrPng };
};
