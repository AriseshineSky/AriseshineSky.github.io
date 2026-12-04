// Fetch English captions for one YouTube video and write a timestamped plain-text file.
// Usage: node fetch_transcript.mjs <videoId> <outPath> [lang]
import { YoutubeTranscript } from '/home/sky/.pi/agent/vendor/pi-skills/youtube-transcript/node_modules/youtube-transcript-plus/dist/youtube-transcript-plus.js';
import { writeFileSync } from 'node:fs';

const [videoId, outPath, lang = 'en'] = process.argv.slice(2);
if (!videoId || !outPath) {
  console.error('Usage: node fetch_transcript.mjs <videoId> <outPath> [lang]');
  process.exit(1);
}

const fmt = (s) => {
  const h = Math.floor(s / 3600), m = Math.floor((s % 3600) / 60), sec = Math.floor(s % 60);
  return h > 0 ? `${h}:${String(m).padStart(2, '0')}:${String(sec).padStart(2, '0')}` : `${m}:${String(sec).padStart(2, '0')}`;
};

const sleep = (ms) => new Promise((r) => setTimeout(r, ms));

let lastErr;
for (let attempt = 1; attempt <= 5; attempt++) {
  try {
    const items = await YoutubeTranscript.fetchTranscript(videoId, { lang });
    const lines = items.map((e) => `[${fmt(e.offset / 1000)}] ${e.text.replace(/\s+/g, ' ').trim()}`);
    writeFileSync(outPath, lines.join('\n') + '\n');
    console.log(`OK ${videoId} -> ${outPath} (${items.length} cues, lang=${lang})`);
    process.exit(0);
  } catch (e) {
    lastErr = e;
    console.error(`attempt ${attempt} failed for ${videoId}: ${e.message}`);
    await sleep(3000 * attempt);
  }
}
console.error(`FAILED ${videoId}: ${lastErr && lastErr.message}`);
process.exit(1);
