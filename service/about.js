// Settings → About's QR codes (qr.js), for a phone: Home+'s page on GitHub, and the form for a compatibility
// report. The two addresses are written here and nowhere else: a caller names one of them, and nothing it
// sends is ever encoded.
'use strict';

const qr = require('./qr');

const PROJECT = 'https://github.com/pbalazaar/home-plus';

module.exports = function createAbout({ version }) {
  const links = {
    project: PROJECT,
    // .github/ISSUE_TEMPLATE/compatibility.yml: GitHub fills a form's field from a query parameter named for
    // its id, so "Home+ version" comes filled in
    report: `${PROJECT}/issues/new?template=compatibility.yml&version=${encodeURIComponent(version)}`
  };

  // the code for one of them, as a PNG; null for any other name (the names every object has, too)
  function qrPng(name) {
    return Object.prototype.hasOwnProperty.call(links, name) ? qr.png(links[name], 10) : null;
  }

  return { qrPng };
};
