/* Coal release helper, run by Release-Coal.ps1 on Chad's PC (Node 18+).
 *
 * The release key lives only in %USERPROFILE%\.coal-release (never in the source folder):
 *   release-key.pem     private key (ECDSA P-256). Keep it safe and backed up: without it no update can
 *                       ever be published to people who installed Coal with the matching public key.
 *   release-public.pem  public key (goes into the app and the site)
 * CoalStudio.gg only accepts an upload signed with that key, so no password or token is needed.
 *
 *   node release-tool.mjs setup <header.h>          make the key if missing; write the app's key header
 *   node release-tool.mjs sign <installer> <version> <notes.txt> <out.json>
 *   node release-tool.mjs upload <manifest.json> <installer>
 *   node release-tool.mjs terms <legal.js> <out.txt>     the website's Terms of Service for the installer
 */
import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';

const DIR = path.join(os.homedir(), '.coal-release');
const KEY = path.join(DIR, 'release-key.pem');
const PUB = path.join(DIR, 'release-public.pem');
const BASE = process.env.COAL_RELEASE_BASE || 'https://coalstudio.gg';
const signedText = (m) => ['coal-update', m.version, m.file, String(m.size), m.sha256].join('\n');
const die = (msg) => (console.error('ERROR: ' + msg), process.exit(1));

const [cmd, ...a] = process.argv.slice(2);

if (cmd === 'setup') {
	fs.mkdirSync(DIR, { recursive: true });
	if (!fs.existsSync(KEY)) {
		const { privateKey, publicKey } = crypto.generateKeyPairSync('ec', { namedCurve: 'P-256' });
		fs.writeFileSync(KEY, privateKey.export({ type: 'pkcs8', format: 'pem' }), { mode: 0o600 });
		fs.writeFileSync(PUB, publicKey.export({ type: 'spki', format: 'pem' }));
		console.log('NEW release key made in ' + DIR + '. Back that folder up somewhere safe.');
	}
	const jwk = crypto.createPublicKey(fs.readFileSync(PUB)).export({ format: 'jwk' });
	const hex = (b64) => [...Buffer.from(b64, 'base64url')].map((x) => '0x' + x.toString(16).padStart(2, '0')).join(', ');
	const header = `/* Coal: the public half of the release key (installer/release-tool.mjs). Updates must be signed with the
 * matching private key, which only exists on the release PC. Generated file. */
#pragma once
static const unsigned char kCoalUpdateKeyX[32] = {${hex(jwk.x)}};
static const unsigned char kCoalUpdateKeyY[32] = {${hex(jwk.y)}};
`;
	if (a[0]) {
		const old = fs.existsSync(a[0]) ? fs.readFileSync(a[0], 'utf8') : '';
		if (old !== header) fs.writeFileSync(a[0], header);
	}
	console.log('PUBLIC_KEY_ONE_LINE=' + fs.readFileSync(PUB, 'utf8').trim().replace(/\r?\n/g, '\\n'));
} else if (cmd === 'sign') {
	const [installer, version, notesFile, out] = a;
	if (!fs.existsSync(KEY)) die('no release key. Run setup first.');
	const buf = fs.readFileSync(installer);
	const m = { version, file: path.basename(installer), size: buf.length, sha256: crypto.createHash('sha256').update(buf).digest('hex') };
	m.sig = crypto.sign('sha256', Buffer.from(signedText(m)), { key: fs.readFileSync(KEY), dsaEncoding: 'ieee-p1363' }).toString('base64');
	m.notes = notesFile && fs.existsSync(notesFile) ? fs.readFileSync(notesFile, 'utf8').split(/\r?\n/).map((s) => s.trim()).filter(Boolean).slice(0, 12) : [];
	// Check our own signature before it leaves this PC.
	if (!crypto.verify('sha256', Buffer.from(signedText(m)), { key: fs.readFileSync(PUB), dsaEncoding: 'ieee-p1363' }, Buffer.from(m.sig, 'base64'))) die('signature self-check failed');
	fs.writeFileSync(out, JSON.stringify(m, null, 2));
	console.log(`Signed ${m.file} (${(m.size / 1048576).toFixed(1)} MB, sha256 ${m.sha256.slice(0, 12)}...)`);
} else if (cmd === 'upload') {
	const [manifestFile, installer] = a;
	const m = JSON.parse(fs.readFileSync(manifestFile, 'utf8'));
	const size = fs.statSync(installer).size;
	if (size !== m.size) die('the installer changed after it was signed. Run the release again.');
	console.log(`Uploading ${m.file} to ${BASE} (${(size / 1048576).toFixed(0)} MB)...`);
	// Read the file in 1 MB pieces and show progress as they go out.
	async function* pieces() {
		let sent = 0, shown = -5;
		for await (const c of fs.createReadStream(installer, { highWaterMark: 1 << 20 })) {
			sent += c.length;
			const pct = Math.floor((sent * 100) / size);
			if (pct >= shown + 5) (shown = pct), process.stdout.write(`  ${pct}%\r`);
			yield c;
		}
	}
	const r = await fetch(`${BASE}/api/release/upload`, {
		method: 'PUT',
		headers: { 'content-type': 'application/octet-stream', 'content-length': String(size), 'x-coal-release': Buffer.from(JSON.stringify(m)).toString('base64') },
		body: pieces(),
		duplex: 'half',
	});
	const j = await r.json().catch(() => ({}));
	if (!r.ok) die(`upload failed (${r.status}): ${j.error || ''}`);
	console.log(`Published Coal ${j.latest}: ${j.url}`);
} else if (cmd === 'terms') {
	// Turns the website's Terms of Service (Coal Website/src/legal.js) into plain text for the installer's
	// "I accept" page, so the installer always shows the same terms as coalstudio.gg/terms.
	const [legalJs, out] = a;
	const src = fs.readFileSync(legalJs, 'utf8');
	const updated = (src.match(/const UPDATED = '([^']+)'/) || [])[1] || '';
	const contact = (src.match(/const CONTACT = '([^']+)'/) || [])[1] || '';
	const body = (src.match(/export const termsPage = \(\) => doc\('Terms of Service', `([\s\S]*?)`\);/) || [])[1];
	if (!body) die('could not find the Terms of Service in ' + legalJs);
	const ent = { '&amp;': '&', '&lt;': '<', '&gt;': '>', '&quot;': '"', '&#39;': "'", '&nbsp;': ' ' };
	let t = body
		.replace(/\$\{CONTACT\}/g, contact)
		.replace(/<h2>([\s\S]*?)<\/h2>/g, (_, h) => `\n\n${h.toUpperCase()}\n`)
		.replace(/<li>/g, '\n  - ')
		.replace(/<\/p>/g, '\n')
		.replace(/<[^>]+>/g, '')
		.replace(/&[a-z#0-9]+;/g, (e) => ent[e] || e)
		.replace(/[ \t]+\n/g, '\n')
		.replace(/\n+(  - )/g, '\n$1')
		.replace(/\n{3,}/g, '\n\n')
		.trim();
	const text = `COAL TERMS OF SERVICE\nLast updated ${updated}\n\n${t}\n\nPRIVACY\nHow Coal handles your data: https://coalstudio.gg/privacy\nThese terms online: https://coalstudio.gg/terms\n`;
	fs.writeFileSync(out, '\ufeff' + text.replace(/\n/g, '\r\n'));
	console.log(`Terms of Service (updated ${updated}) ready for the installer`);
} else {
	die('usage: setup <header> | sign <installer> <version> <notes> <out> | upload <manifest> <installer> | terms <legal.js> <out.txt>');
}
