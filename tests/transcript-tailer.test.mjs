import assert from 'node:assert/strict';
import { appendFileSync, mkdirSync, mkdtempSync, rmSync, writeFileSync } from 'node:fs';
import { tmpdir } from 'node:os';
import { join } from 'node:path';
import test from 'node:test';

import {
  cleanUserInputContent,
  extractBackgroundTaskLifecycle,
  extractUserMessageAndAttachments,
  normalizeTranscriptEntry,
  TranscriptTailer,
} from '../sidecars/island/transcript-tailer.mjs';

test('cleanUserInputContent extracts USER_REQUEST and strips system metadata', () => {
  const raw = '<USER_REQUEST>\n你好，帮我看下这个报错\n</USER_REQUEST>\n<ADDITIONAL_METADATA>\ntime: 2026\n</ADDITIONAL_METADATA>';
  assert.equal(cleanUserInputContent(raw), '你好，帮我看下这个报错');
});

test('TranscriptTailer handles byte-offset partial UTF-8 line splits, truncated_fields, and step_index upserts', () => {
  const tempRoot = mkdtempSync(join(tmpdir(), 'agy-island-tail-'));
  const convId = 'eeeeeeee-eeee-eeee-eeee-eeeeeeeeeeee';
  const logsDir = join(tempRoot, 'brain', convId, '.system_generated', 'logs');
  mkdirSync(logsDir, { recursive: true });

  const transcriptPath = join(logsDir, 'transcript.jsonl');
  const fullPath = join(logsDir, 'transcript_full.jsonl');

  const line1 = JSON.stringify({
    step_index: 0,
    source: 'USER_EXPLICIT',
    type: 'USER_INPUT',
    status: 'DONE',
    content: '<USER_REQUEST>\n第一轮提问\n</USER_REQUEST>',
  }) + '\n';

  const toolOnlyLine = JSON.stringify({
    step_index: 1,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    content: '',
    tool_calls: [{ name: 'read_file', args: { Path: 'a.txt' } }],
  }) + '\n';

  const line2Obj = {
    step_index: 2,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    model: 'gemini-4',
    content: '长内容被截断预览...',
    truncated_fields: ['content'],
  };
  const line2Buf = Buffer.from(JSON.stringify(line2Obj) + '\n', 'utf8');

  writeFileSync(fullPath, JSON.stringify({
    step_index: 2,
    type: 'PLANNER_RESPONSE',
    content: '这是从 transcript_full.jsonl 恢复的完整中文长回答内容！',
  }) + '\n', 'utf8');

  // Write line 1 + tool-only step + split line 2 right inside multi-byte UTF-8 sequence.
  const splitIdx = line2Buf.indexOf(0xe8); // First byte of a Chinese char
  const firstHalf = Buffer.concat([Buffer.from(line1 + toolOnlyLine, 'utf8'), line2Buf.subarray(0, splitIdx + 1)]);
  writeFileSync(transcriptPath, firstHalf);

  const tailer = new TranscriptTailer({ appDataDir: tempRoot });
  try {
    tailer.setConversation(convId);
    let msgs = tailer.getMessages();
    assert.equal(msgs.length, 1);
    assert.equal(msgs[0].role, 'user');
    assert.equal(msgs[0].text, '第一轮提问');

    // Append remaining bytes of line 2
    appendFileSync(transcriptPath, line2Buf.subarray(splitIdx + 1));
    tailer.pollOnce();

    msgs = tailer.getMessages();
    assert.equal(msgs.length, 2);
    assert.equal(msgs[1].role, 'assistant');
    assert.equal(msgs[1].text, '这是从 transcript_full.jsonl 恢复的完整中文长回答内容！');

    // Incremental append of another truncated step verifies byte-offset FullTranscriptIndex sync
    appendFileSync(
      fullPath,
      JSON.stringify({
        step_index: 3,
        type: 'PLANNER_RESPONSE',
        content: '第二次增量追加到 full 日志的完整回答！',
      }) + '\n',
      'utf8'
    );
    appendFileSync(
      transcriptPath,
      JSON.stringify({
        step_index: 3,
        source: 'MODEL',
        type: 'PLANNER_RESPONSE',
        status: 'DONE',
        content: '截断预览2...',
        truncated_fields: ['content'],
      }) + '\n',
      'utf8'
    );
    tailer.pollOnce();

    msgs = tailer.getMessages();
    assert.equal(msgs.length, 3);
    assert.equal(msgs[2].text, '第二次增量追加到 full 日志的完整回答！');
  } finally {
    tailer.close();
    rmSync(tempRoot, { recursive: true, force: true });
  }
});

test('extractUserMessageAndAttachments strips island prompt block, keeps image-only messages, and deduplicates host media', () => {
  const convId = '50b3f609-caf7-4f09-ac1d-e3829350c576';

  const islandRaw = `<USER_REQUEST>\n用户粘贴了本地图片附件，请使用 read_file 查看以下图片后回答：\n- C:\\Users\\Demo\\brain\\${convId}\\island_attachments\\paste-1797577506107-0.png\n\n还是有工具调用的内容输出\n</USER_REQUEST>`;
  const resIsland = extractUserMessageAndAttachments(islandRaw);
  assert.equal(resIsland.text, '还是有工具调用的内容输出');
  assert.deepEqual(resIsland.attachments, [
    {
      kind: 'image',
      name: 'paste-1797577506107-0.png',
      url: `/api/attachments/${convId}/island_attachments/paste-1797577506107-0.png`,
    },
  ]);

  // Image-only island message (no text) must still be normalized instead of dropped.
  const imageOnlyEntry = normalizeTranscriptEntry({
    step_index: 10,
    source: 'USER_EXPLICIT',
    type: 'USER_INPUT',
    status: 'DONE',
    content: `<USER_REQUEST>\n用户粘贴了本地图片附件，请使用 read_file 查看以下图片后回答：\n- C:\\Users\\Demo\\brain\\${convId}\\island_attachments\\paste-999-0.webp\n</USER_REQUEST>`,
  });
  assert.ok(imageOnlyEntry);
  assert.equal(imageOnlyEntry.text, '');
  assert.equal(imageOnlyEntry.attachments.length, 1);
  assert.equal(imageOnlyEntry.attachments[0].name, 'paste-999-0.webp');

  // Host .user_uploaded image + non-image docx + duplicate metadata list
  const hostEntry = normalizeTranscriptEntry({
    step_index: 11,
    source: 'USER_EXPLICIT',
    type: 'USER_INPUT',
    status: 'DONE',
    content: `<USER_REQUEST>\n\n</USER_REQUEST>\n<ADDITIONAL_METADATA>\nThe user has uploaded 1 image(s):\n- C:/Users/Demo/brain/${convId}/.user_uploaded/media_123.jpg\n</ADDITIONAL_METADATA>`,
    media: [
      {
        mime_type: 'image/png',
        uri: `C:/Users/Demo/brain/${convId}/.user_uploaded/media_123.jpg`,
      },
      {
        mime_type: 'application/vnd.openxmlformats-officedocument.wordprocessingml.document',
        uri: `C:/Users/Demo/brain/${convId}/.user_uploaded/report.docx`,
      },
    ],
  });
  assert.ok(hostEntry);
  assert.equal(hostEntry.text, '');
  assert.deepEqual(hostEntry.attachments, [
    {
      kind: 'image',
      name: 'media_123.jpg',
      url: `/api/attachments/${convId}/.user_uploaded/media_123.jpg`,
    },
  ]);
});

test('normalizeTranscriptEntry surfaces summarized thinking, focus and steps while filtering raw tool calls', () => {
  // 1. Thinking alongside raw read_file -> emits thought without exposing read_file path
  const thoughtStep = normalizeTranscriptEntry({
    step_index: 20,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    thinking: '分析当前窗口尺寸与缩放异常的根因。检查动画插值逻辑与 WebView2 尺寸锁定策略。',
    content: '',
    tool_calls: [
      { name: 'read_file', args: { Path: '"g:\\secret\\private.cpp"' } },
    ],
  });
  assert.ok(thoughtStep);
  assert.equal(thoughtStep.role, 'thought');
  assert.equal(thoughtStep.summary, '分析当前窗口尺寸与缩放异常的根因。');
  assert.ok(!JSON.stringify(thoughtStep).includes('private.cpp'));

  // 2. update_focus & update_steps without content -> emits thought with focus & checklist
  const progressStep = normalizeTranscriptEntry({
    step_index: 21,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    content: '',
    tool_calls: [
      { name: 'update_focus', args: { focus: '"Repairing animation geometry"' } },
      {
        name: 'update_steps',
        args: {
          steps: JSON.stringify([
            { title: '检查原因', status: 'done' },
            { title: '修改动画逻辑', status: 'in_progress' },
          ]),
        },
      },
      { name: 'edit_file', args: { Path: '"src/panel.cpp"' } },
    ],
  });
  assert.ok(progressStep);
  assert.equal(progressStep.role, 'thought');
  assert.equal(progressStep.focus, 'Repairing animation geometry');
  assert.equal(progressStep.summary, 'Repairing animation geometry');
  assert.equal(progressStep.steps.length, 2);
  assert.equal(progressStep.steps[1].status, 'in_progress');
  assert.ok(!JSON.stringify(progressStep).includes('panel.cpp'));

  // 3. Final assistant reply with thinking -> keeps role='assistant' and thinkingSummary
  const replyWithThought = normalizeTranscriptEntry({
    step_index: 22,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    thinking: '已验证所有单元测试通过，可以向用户总结最终结果。',
    content: '已完成全部修改并部署验证。',
    model: 'gemini-4',
  });
  assert.ok(replyWithThought);
  assert.equal(replyWithThought.role, 'assistant');
  assert.equal(replyWithThought.text, '已完成全部修改并部署验证。');
  assert.equal(replyWithThought.thinkingSummary, '已验证所有单元测试通过，可以向用户总结最终结果。');

  // 4. Pure raw tool call with empty content/thinking/focus/steps -> filtered (null)
  const rawOnly = normalizeTranscriptEntry({
    step_index: 23,
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    content: '',
    tool_calls: [{ name: 'read_file', args: { Path: '"a.txt"' } }],
  });
  assert.equal(rawOnly, null);

  // 5. Recoverable raw tool/MCP retry error (type='GENERIC', status='ERROR') -> suppressed (null)
  const toolRetryErr = normalizeTranscriptEntry({
    step_index: 24,
    source: 'MODEL',
    type: 'GENERIC',
    status: 'ERROR',
    error: 'Atomic edit aborted (0 files modified): target text not found.',
  });
  assert.equal(toolRetryErr, null);

  // 6. Genuine conversation-level ERROR_MESSAGE -> surfaced as role='error'
  const convErr = normalizeTranscriptEntry({
    step_index: 25,
    source: 'SYSTEM',
    type: 'ERROR_MESSAGE',
    status: 'ERROR',
    error: 'Upstream model rate limit exceeded',
  });
  assert.ok(convErr);
  assert.equal(convErr.role, 'error');
  assert.equal(convErr.text, 'Upstream model rate limit exceeded');
});

test('extractBackgroundTaskLifecycle only matches real RUNNING tool outputs and ignores prose/source code', () => {
  // Assistant reply mentioning the pattern in documentation/prose must NEVER start a pending task.
  const proseReply = extractBackgroundTaskLifecycle({
    source: 'MODEL',
    type: 'PLANNER_RESPONSE',
    status: 'DONE',
    content: '捕获后台任务启动（Tool is running as a background task with task id: ...）',
  });
  assert.deepEqual(proseReply.started, []);

  // Completed read_file output containing source code mentioning the pattern must NEVER start a task.
  const doneReadFile = extractBackgroundTaskLifecycle({
    source: 'MODEL',
    type: 'GENERIC',
    status: 'DONE',
    content: 'Tool is running as a background task with task id: 55555555/task-901',
  });
  assert.deepEqual(doneReadFile.started, []);

  // Real RUNNING background command entry MUST be captured.
  const realBg = extractBackgroundTaskLifecycle({
    source: 'MODEL',
    type: 'GENERIC',
    status: 'RUNNING',
    content: 'Created At: 2026-12-18\nTool is running as a background task with task id: 03aa1a73-a864-468b-bcf8-5407436c8201/task-748\nLog output:',
  });
  assert.deepEqual(realBg.started, ['03aa1a73-a864-468b-bcf8-5407436c8201/task-748']);

  // Real SYSTEM_MESSAGE completion MUST clear it.
  const realDone = extractBackgroundTaskLifecycle({
    source: 'SYSTEM',
    type: 'SYSTEM_MESSAGE',
    status: 'DONE',
    content: '<SYSTEM_MESSAGE>\n[Message] sender=03aa1a73-a864-468b-bcf8-5407436c8201/task-748 content=Task id "03aa1a73-a864-468b-bcf8-5407436c8201/task-748" finished with result:',
  });
  assert.ok(realDone.finished.includes('03aa1a73-a864-468b-bcf8-5407436c8201/task-748'));
});
