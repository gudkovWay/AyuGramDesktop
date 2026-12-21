import { realpath, stat, readFile } from 'node:fs/promises';
import { dirname, join } from 'node:path';
import { pathToFileURL } from 'node:url';
import { createRequire } from 'node:module';

const executable = Bun.which('omp');
if (!executable) throw new Error('OMP is not installed');
const root = dirname(dirname(await realpath(executable)));
const load = relative => import(pathToFileURL(join(root, relative)).href);
const { getTinyModelsCacheDir } = await load('../pi-utils/src/dirs.ts');
const { getSttModelSpec, DEFAULT_STT_MODEL_KEY } = await load('src/stt/models.ts');
const spec = getSttModelSpec(DEFAULT_STT_MODEL_KEY);
if (spec?.engine !== 'sherpa') throw new Error('Installed OMP default ASR engine has changed; adapter requires review');
const require = createRequire(pathToFileURL(join(root, 'src/stt/asr-worker.ts')));
if (process.argv[2] === '--download') {
  require.resolve('sherpa-onnx-node');
  const { SttClient } = await load('src/stt/asr-client.ts');
  const client = new SttClient();
  try {
    const result = await client.downloadModel(spec.key, { signal: AbortSignal.timeout(480_000) });
    if (!result.ok) throw new Error(result.error || 'OMP ASR model download failed');
    console.log(JSON.stringify({ model: spec.key, downloaded: true }));
  } finally {
    await client.terminate();
  }
  process.exit(0);
}
let prerequisite = '';
try {
  require.resolve('sherpa-onnx-node');
  for (const file of Object.values(spec.files)) {
    if (!(await stat(join(getTinyModelsCacheDir(), spec.repo, file))).size) throw new Error('Empty model file');
  }
} catch {
  prerequisite = `OMP ASR prerequisite missing: installed sherpa-onnx-node and cached ${spec.key} weights are required. This bridge does not install dependencies or download models implicitly.`;
}
if (process.argv[2] === '--check') {
  console.log(JSON.stringify({ model: spec.key, cache: getTinyModelsCacheDir(), ready: !prerequisite, reason: prerequisite }));
  process.exit(0);
}
if (prerequisite) throw new Error(prerequisite);
const bytes = await readFile(process.argv[2]);
if (bytes.length % 4 || bytes.length > 128 * 1024 * 1024) throw new Error('Invalid or oversized 16 kHz mono f32 audio');
const audio = new Float32Array(bytes.buffer, bytes.byteOffset, bytes.length / 4);
const { SttClient } = await load('src/stt/asr-client.ts');
const client = new SttClient();
try {
  const text = await client.transcribe(spec.key, audio, { signal: AbortSignal.timeout(300_000) });
  console.log(text);
} finally {
  await client.terminate();
}
