// Shared by the /docker pages: copy buttons, and links to the app on a local copy of the site.
if (['localhost', '127.0.0.1'].includes(location.hostname)) for (const a of document.querySelectorAll('a[data-app]')) a.href = '/shell/dockerontab.html';
for (const box of document.querySelectorAll('.copy')) {
  const b = document.createElement('button'); b.type = 'button'; b.textContent = 'Copy';
  b.onclick = async () => {
    const code = box.querySelector('code');
    try { await navigator.clipboard.writeText(code.textContent.trimEnd()); b.textContent = 'Copied'; }
    catch { getSelection().selectAllChildren(code); b.textContent = 'Selected'; }
    setTimeout(() => { b.textContent = 'Copy'; }, 1600);
  };
  box.append(b);
}
