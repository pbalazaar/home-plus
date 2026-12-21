/* Settings' pages as the panel over other apps gets them, from the service's own code (service/test/settings_pages.c
 * says what tv can hold), for test/qml-sizes.test.js and tools/qml-check. */
'use strict';

const path = require('path');
const { execFileSync } = require('child_process');

const PROGRAM = path.join(__dirname, '../service/build', process.platform, 'settings-pages'); /* (make -C service) */

const settingsPages = (tv) => JSON.parse(execFileSync(PROGRAM, [JSON.stringify(tv)], { encoding: 'utf8' }));

module.exports = { settingsPages };
