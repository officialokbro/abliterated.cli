using System;
using System.Collections.Concurrent;
using System.Diagnostics;
using System.Threading;

public class FakeClaude
{
    static readonly ConcurrentQueue<string> Q = new ConcurrentQueue<string>();
    static volatile bool s_int = false;
    static volatile bool s_eof = false;

    static void Out(string s) { Console.Out.Write(s + "\n"); Console.Out.Flush(); }

    // JSON string escaping for paths: backslashes, quotes, control chars.
    static string Esc(string s)
    {
        var b = new System.Text.StringBuilder();
        foreach (char c in s)
        {
            if (c == '"' || c == '\\') b.Append('\\').Append(c);
            else if (c < 0x20) b.Append("\\u").Append(((int)c).ToString("x4"));
            else b.Append(c);
        }
        return b.ToString();
    }
    static void Pause(int ms) { Thread.Sleep(ms); }

    static void Reader()
    {
        string l;
        while ((l = Console.ReadLine()) != null)
        {
            if (l.Contains("_interrupt")) { s_int = true; continue; }
            Q.Enqueue(l);
        }
        s_eof = true;
    }

    static string Next(int timeoutMs)
    {
        var sw = Stopwatch.StartNew();
        while (sw.ElapsedMilliseconds < timeoutMs)
        {
            string s;
            if (Q.TryDequeue(out s)) return s;
            if (s_eof) return "__eof__";
            Thread.Sleep(15);
        }
        return null;
    }

    static void Main(string[] args)
    {
        var t = new Thread(Reader); t.IsBackground = true; t.Start();

        int turn = 0;
        bool failed = false;
        bool huge = false;
        while (true)
        {
            string line = Next(600000);
            if (line == null || line == "__eof__") break;

            if (line.Contains("_init"))
            {
                Out("{\"type\":\"control_response\",\"response\":{\"request_id\":\"req_1_init\",\"subtype\":\"success\",\"response\":{\"commands\":[" +
                    "{\"name\":\"compact\",\"description\":\"Free up context\",\"argumentHint\":\"\"}," +
                    "{\"name\":\"review\",\"description\":\"Review the working tree\",\"argumentHint\":\"[path]\"}]," +
                    "\"models\":[{\"value\":\"claude-opus-4-7\",\"displayName\":\"Opus 4.7\"},{\"value\":\"claude-sonnet-4-6\",\"displayName\":\"Sonnet 4.6\"}]}}}");
                continue;
            }
            if (line.Contains("\"type\":\"control_response\""))
            {
                // The permission was answered: hand back a long tool result so
                // the card's result area and its clip hint get exercised.
                Pause(250);
                // `huge` makes the result long in both directions: 400 rows, the third
                // one a single 4000-character token, so the card has to clip
                // rows and wrap a word that cannot be broken at a space.
                string big = "";
                int rows = huge ? 400 : 30;
                for (int i = 1; i <= rows; i++)
                {
                    if (rows > 30 && i == 3) big += new string('y', 4000) + "\\n";
                    else big += i.ToString("00") + "  queue depth " + (i * 3) + "  worker " + (i % 4) + "  retry " + (i % 3) + "\\n";
                }
                Out("{\"type\":\"user\",\"message\":{\"role\":\"user\",\"content\":[{\"type\":\"tool_result\",\"tool_use_id\":\"tu" + turn + "\",\"content\":\"" + big + "\",\"is_error\":false}]}}");
                Pause(150);
                Out("{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"done\",\"total_cost_usd\":0.0011}");
                continue;
            }
            if (!line.Contains("\"type\":\"user\"")) continue;

            turn++;
            // The smoke test asserts on this file: what the app typed reached
            // the CLI's stdin, which is the whole point of the harness.
            try { System.IO.File.AppendAllText(System.IO.Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "prompts.log"), line + "\n"); } catch { }
            s_int = false;
            bool edit = line.Contains("edit");
            huge = line.Contains("huge");   // read again when the permission is answered
            bool slow = line.Contains("slow");
            if (line.Contains("fail") && !failed)
            {
                failed = true;
                Pause(160);
                Out("{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true,\"result\":\"API Error: 403 claude-opus-4-7 needs the Pro plan\",\"total_cost_usd\":0}");
                continue;
            }

            Pause(120);
            Out("{\"type\":\"system\",\"subtype\":\"init\",\"session_id\":\"fake-session-1\",\"model\":\"claude-opus-4-7\",\"cwd\":\"" + Esc(System.Environment.CurrentDirectory) + "\"}");
            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_start\",\"index\":0,\"content_block\":{\"type\":\"thinking\",\"thinking\":\"\"}}}");
            Pause(120);
            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_delta\",\"index\":0,\"delta\":{\"type\":\"thinking_delta\",\"thinking\":\"Turn " + turn + ": the drain loop drops items when the queue is full, so a retry with a small sleep is the least invasive fix.\"}}}");
            Pause(120);
            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_stop\",\"index\":0}}");
            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_start\",\"index\":1,\"content_block\":{\"type\":\"text\",\"text\":\"\"}}}");

            string prose = "The queue drains one job at a time and hands the buffer straight to the next worker, so a full queue silently drops the tail. I would wrap the drain in a retry with a short sleep, keep the backoff small so the test suite stays fast, and log a line when the retry fires so the drop is visible in telemetry. The `drain_workers` flag takes **three** retries before the queue clears, and the **`timeout_ms`** value is in milliseconds. See https://example.com/docs/drain for the retry notes, or www.example.org/queue for the older write-up. The [queue notes](https://example.com/docs/queue) cover the rest, and a plain [bracket] stays plain.";

            // The bench asks for a signature word; a stub that cannot say it back
            // would make every case look disobedient.
            if (line.Contains("BENCH-OK")) prose = "BENCH-OK";
            if (line.Contains("long"))
                prose += " https://example.com/" + new string('x', 220) + " end of the long token.";
            bool interrupted = false;
            if (slow)
            {
                for (int i = 0; i < 12 && !interrupted; i++)
                {
                    Pause(500);
                    if (s_int) interrupted = true;
                    Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\" still working on it.\"}}}");
                }
            }
            if (interrupted)
            {
                Out("{\"type\":\"result\",\"subtype\":\"error_during_execution\",\"is_error\":true,\"result\":\"Interrupted by user\",\"total_cost_usd\":0.0004}");
                continue;
            }

            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_delta\",\"index\":1,\"delta\":{\"type\":\"text_delta\",\"text\":\"" + prose + "\"}}}");
            Pause(140);
            Out("{\"type\":\"stream_event\",\"api_message_id\":\"m" + turn + "\",\"event\":{\"type\":\"content_block_stop\",\"index\":1}}");
            if (edit)
            {
                Out("{\"type\":\"assistant\",\"message\":{\"id\":\"m" + turn + "\",\"content\":[" +
                    "{\"type\":\"thinking\",\"thinking\":\"Turn " + turn + ": the drain loop drops items when the queue is full, so a retry with a small sleep is the least invasive fix.\"}," +
                    "{\"type\":\"text\",\"text\":\"" + prose + "\"}," +
                    "{\"type\":\"tool_use\",\"id\":\"tu" + turn + "\",\"name\":\"Edit\",\"input\":{\"file_path\":\"src/worker/queue.cpp\"," +
                    "\"old_string\":\"void Worker::Drain()\\n{\\n    for (auto& job : queue) run(job);\\n    queue.clear();\\n}\"," +
                    "\"new_string\":\"void Worker::Drain()\\n{\\n    drainAll:\\n    for (auto& job : queue) run(job);\\n    queue.DrainAll(kRetry);\\n}\"}}],\"usage\":{\"input_tokens\":1234,\"cache_creation_input_tokens\":5000,\"cache_read_input_tokens\":40000}}}");
                Pause(200);
                Out("{\"type\":\"control_request\",\"request_id\":\"perm_" + turn + "\",\"request\":{\"subtype\":\"can_use_tool\",\"tool_use_id\":\"tu" + turn + "\",\"tool_name\":\"Edit\",\"description\":\"Edit src/worker/queue.cpp\",\"input\":{\"file_path\":\"src/worker/queue.cpp\"}}}");
            }
            else
            {
                Out("{\"type\":\"assistant\",\"message\":{\"id\":\"m" + turn + "\",\"content\":[" +
                    "{\"type\":\"thinking\",\"thinking\":\"Turn " + turn + ": the drain loop drops items when the queue is full, so a retry with a small sleep is the least invasive fix.\"}," +
                    "{\"type\":\"text\",\"text\":\"" + prose + "\"}],\"usage\":{\"input_tokens\":1234,\"cache_creation_input_tokens\":5000,\"cache_read_input_tokens\":40000}}}");
                Pause(80);
                Out("{\"type\":\"result\",\"subtype\":\"success\",\"is_error\":false,\"result\":\"done\",\"total_cost_usd\":0.00" + (10 + turn) + "}");
            }
        }
    }
}