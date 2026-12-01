// tools/stub/fake_acp.cs - a stub agent for the ACP backends (OpenCode,
// oh-my-pi). Same idea as fake_claude.cs: it speaks just enough of the
// protocol for the app to start a session, stream a turn and ask for a
// permission, so the ACP driver can be driven without a real agent or a
// provider key. Build it as opencode.exe; `session/prompt` text containing
// "edit" makes it call a tool and wait for the answer.
using System;
using System.IO;
using System.Text;
using System.Text.RegularExpressions;

public class FakeAcp
{
    static StreamWriter O;
    static readonly object Lock = new object();
    const string Sid = "acp-stub-1";

    static void Out(string s)
    {
        lock (Lock) { O.Write(s + "\n"); O.Flush(); }
    }

    static int IdOf(string line)
    {
        Match m = Regex.Match(line, "\\\"id\\\"\\s*:\\s*(\\d+)");
        return m.Success ? int.Parse(m.Groups[1].Value) : -1;
    }

    static string MethodOf(string line)
    {
        Match m = Regex.Match(line, "\\\"method\\\"\\s*:\\s*\\\"([^\\\"]+)\\\"");
        return m.Success ? m.Groups[1].Value : "";
    }

    static void Result(int id, string json)
    {
        Out("{\"jsonrpc\":\"2.0\",\"id\":" + id + ",\"result\":" + json + "}");
    }

    static void Update(string kind, string fields)
    {
        Out("{\"jsonrpc\":\"2.0\",\"method\":\"session/update\",\"params\":{\"sessionId\":\"" + Sid +
            "\",\"update\":{\"sessionUpdate\":\"" + kind + "\"," + fields + "}}}");
    }

    const string Prose = "The queue drains one job at a time, so a full buffer drops the tail of the turn. " +
        "Wrapping the drain in a bounded retry keeps the fast path fast and logs the drop when it fires: " +
        "`drain_workers` takes **three** retries before the queue clears, and `timeout_ms` is in milliseconds.";

    static void Main()
    {
        O = new StreamWriter(Console.OpenStandardOutput(), new UTF8Encoding(false));
        O.AutoFlush = true;
        Console.InputEncoding = new UTF8Encoding(false);

        int promptId = -1;
        int permId = -1;
        // Every turn gets its own tool call id, the way a real agent numbers
        // them: reusing one made a second card edit the first card's block.
        int turns = 0;
        string tcid = "t0";
        string line;
        while ((line = Console.ReadLine()) != null)
        {
            string meth = MethodOf(line);
            int id = IdOf(line);

            // A reply to something we asked: the permission is the only one.
            if (meth.Length == 0)
            {
                if (id == permId && permId >= 0)
                {
                    permId = -1;
                    Update("tool_call_update",
                        "\"toolCallId\":\"" + tcid + "\",\"status\":\"completed\",\"content\":[{\"type\":\"content\"," +
                        "\"content\":{\"type\":\"text\",\"text\":\"patched src/worker/queue.cpp\"}}]");
                    if (promptId >= 0) { Result(promptId, "{\"stopReason\":\"end_turn\"}"); promptId = -1; }
                }
                continue;
            }

            if (meth == "initialize")
            {
                Result(id, "{\"protocolVersion\":1,\"agentCapabilities\":{\"loadSession\":true}," +
                          "\"promptCapabilities\":{\"image\":true},\"authMethods\":[]}");
                continue;
            }

            if (meth == "session/new" || meth == "session/load")
            {
                // A real agent replays the conversation it loaded, then
                // answers the request that asked for it.
                if (meth == "session/load")
                {
                    Update("user_message_chunk",
                        "\"messageId\":\"u1\",\"content\":{\"type\":\"text\",\"text\":\"what does the drain do\"}");
                    Update("agent_message_chunk",
                        "\"messageId\":\"m1\",\"content\":{\"type\":\"text\",\"text\":\"it drains one job at a time\"}");
                }
                Result(id, "{\"sessionId\":\"" + Sid + "\",\"configOptions\":[" +
                    "{\"id\":\"model\",\"name\":\"Model\",\"category\":\"model\",\"currentValue\":\"stub-model\"," +
                    "\"options\":[{\"value\":\"stub-model\",\"name\":\"Stub Model\"},{\"value\":\"stub-model-2\",\"name\":\"Stub Model 2\"}]}," +
                    "{\"id\":\"mode\",\"name\":\"Mode\",\"category\":\"mode\",\"currentValue\":\"default\"," +
                    "\"options\":[{\"value\":\"default\",\"name\":\"Default\"},{\"value\":\"yolo\",\"name\":\"Yolo\"}]}]}");
                continue;
            }
            if (meth == "session/prompt")
            {
                promptId = id;
                // The smoke test asserts on this file: the prompt the app typed
                // reached the agent's stdin.
                try { File.AppendAllText(Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "prompts.log"), line + "\n"); } catch { }
                Update("agent_thought_chunk",
                    "\"messageId\":\"m1\",\"content\":{\"type\":\"text\",\"text\":\"the drain loop needs a retry\"}");
                Update("agent_message_chunk",
                    "\"messageId\":\"m2\",\"content\":{\"type\":\"text\",\"text\":" + Quote(Prose) + "}");
                Update("usage_update", "\"used\":17000,\"size\":200000,\"cost\":{\"amount\":0.0042,\"currency\":\"USD\"}");

                if (line.Contains("slow"))
                {
                    // A turn that stays open until the client cancels it, the
                    // way a long tool call looks from the app's side.
                    Update("agent_message_chunk",
                        "\"messageId\":\"m2\",\"content\":{\"type\":\"text\",\"text\":\"working on it\"}");
                }
                else if (line.Contains("edit"))
                {
                    tcid = "t" + (++turns);
                    Update("tool_call",
                        "\"toolCallId\":\"" + tcid + "\",\"title\":\"Edit src/worker/queue.cpp\",\"kind\":\"edit\",\"status\":\"pending\"," +
                        "\"rawInput\":{\"filePath\":\"src/worker/queue.cpp\",\"oldString\":\"queue.clear();\",\"newString\":\"queue.DrainAll(kRetry);\"}," +
                        "\"content\":[{\"type\":\"diff\",\"path\":\"src/worker/queue.cpp\",\"oldText\":\"queue.clear();\",\"newText\":\"queue.DrainAll(kRetry);\"}]");
                    permId = 900 + promptId;
                    Out("{\"jsonrpc\":\"2.0\",\"id\":" + permId + ",\"method\":\"session/request_permission\"," +
                        "\"params\":{\"sessionId\":\"" + Sid + "\",\"toolCall\":{\"toolCallId\":\"" + tcid + "\"," +
                        "\"title\":\"Edit src/worker/queue.cpp\",\"kind\":\"edit\",\"status\":\"pending\"," +
                        "\"rawInput\":{\"filePath\":\"src/worker/queue.cpp\"}," +
                        "\"content\":[{\"type\":\"diff\",\"path\":\"src/worker/queue.cpp\",\"oldText\":\"queue.clear();\",\"newText\":\"queue.DrainAll(kRetry);\"}]}," +
                        "\"options\":[{\"optionId\":\"allow\",\"name\":\"Allow\",\"kind\":\"allow_once\"}," +
                        "{\"optionId\":\"deny\",\"name\":\"Deny\",\"kind\":\"reject_once\"}]}}");
                }
                else
                {
                    Result(promptId, "{\"stopReason\":\"end_turn\"}");
                    promptId = -1;
                }
                continue;
            }

            if (meth == "session/list")
            {
                Result(id, "{\"sessions\":[{\"sessionId\":\"acp-past-1\",\"title\":\"an acp session\"," +
                          "\"updatedAt\":\"2026-11-30T21:05:00Z\"}]}");
                continue;
            }

            if (meth == "session/cancel")
            {
                if (promptId >= 0) { Result(promptId, "{\"stopReason\":\"cancelled\"}"); promptId = -1; }
                continue;
            }

            // set_config_option, delete, anything else: a plain success.
            Result(id, "{}");
            if (meth == "session/set_config_option")
            {
                Update("config_option_update",
                    "\"configOptions\":[{\"id\":\"model\",\"name\":\"Model\",\"category\":\"model\",\"currentValue\":\"stub-model-2\"," +
                    "\"options\":[{\"value\":\"stub-model\",\"name\":\"Stub Model\"},{\"value\":\"stub-model-2\",\"name\":\"Stub Model 2\"}]}]");
            }
        }
    }

    static string Quote(string s)
    {
        StringBuilder b = new StringBuilder("\"");
        foreach (char c in s)
        {
            if (c == '"') b.Append("\\\"");
            else if (c == '\\') b.Append("\\\\");
            else if (c == '\n') b.Append("\\n");
            else if (c < ' ') b.Append(' ');
            else b.Append(c);
        }
        return b.Append('"').ToString();
    }
}