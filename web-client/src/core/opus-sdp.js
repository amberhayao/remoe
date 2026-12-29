export const DEFAULT_OPUS_BITRATE_KBPS = 96;

export function validateOpusBitrate(kbps) {
  if (!Number.isInteger(kbps) || kbps < 6 || kbps > 510) {
    throw new RangeError('Opus 码率必须为 6–510 kbps 的整数');
  }
  return kbps * 1000;
}
function audioSections(sdp) {
  const lines = sdp.trimEnd().split(/\r?\n/);
  const sections = [];
  for (const line of lines) {
    if (line.startsWith('m=') || sections.length === 0) sections.push([]);
    sections.at(-1).push(line);
  }
  return sections;
}
export function withOpusBitrate(sdp, kbps) {
  const bps = validateOpusBitrate(kbps);
  let found = false;
  const sections = audioSections(sdp).map((lines) => {
    if (!/^m=audio (?!0 )/.test(lines[0])) return lines;
    for (const mapping of [...lines]) {
      const match = /^a=rtpmap:(\d+) opus\/48000\/2$/i.exec(mapping);
      if (!match) continue;
      found = true;
      const prefix = 'a=fmtp:' + match[1] + ' ';
      const index = lines.findIndex((line) => line.startsWith(prefix));
      const params = index < 0 ? [] : lines[index].slice(prefix.length).split(';')
        .map((p) => p.trim()).filter((p) => p && !/^maxaveragebitrate\s*=/i.test(p));
      params.push('maxaveragebitrate=' + bps);
      const value = prefix + params.join(';');
      if (index < 0) lines.push(value); else lines[index] = value;
    }
    return lines;
  });
  if (!found) throw new Error('浏览器未提供可用的 Opus 音轨');
  return sections.flat().join('\r\n') + '\r\n';
}
export function opusBitrateFromSdp(sdp) {
  for (const lines of audioSections(sdp)) {
    if (!/^m=audio (?!0 )/.test(lines[0])) continue;
    for (const mapping of lines) {
      const match = /^a=rtpmap:(\d+) opus\/48000\/2$/i.exec(mapping);
      if (!match) continue;
      const prefix = 'a=fmtp:' + match[1] + ' ';
      const fmtp = lines.find((line) => line.startsWith(prefix)) ?? '';
      const value = /(?:^|;)\s*maxaveragebitrate\s*=\s*(\d+)\s*(?:;|$)/.exec(fmtp.slice(prefix.length));
      if (!value) return null;
      const bitrate = Number(value[1]);
      return bitrate >= 6000 && bitrate <= 510000 ? bitrate : null;
    }
  }
  return null;
}
