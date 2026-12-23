const fs = require('node:fs');
const path = require('node:path');
const babel = require('@babel/core');
const presetEnv = require('@babel/preset-env');

const dir = __dirname;
const source = fs.readFileSync(path.join(dir, 'app.js'), 'utf8');
const compatible = babel.transformSync(source, {
  presets: [[presetEnv, {targets: {ie: '11'}, modules: false}]],
  comments: false,
  compact: false
}).code + '\n';
const template = fs.readFileSync(path.join(dir, 'index.template.html'), 'utf8');
const marker = '<!-- INLINE_APP -->';
if (template.split(marker).length !== 2 || compatible.toLowerCase().includes('</script')) {
  throw new Error('Invalid template marker or script content');
}
fs.writeFileSync(path.join(dir, 'app.compat.js'), compatible);
fs.writeFileSync(path.join(dir, 'index.html'), template.replace(marker, '<script>\n' + compatible + '\n</script>'));
