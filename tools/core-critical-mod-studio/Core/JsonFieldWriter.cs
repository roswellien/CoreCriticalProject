using System.Buffers;
using System.IO;
using System.Text;
using System.Text.Encodings.Web;
using System.Text.Json;
using System.Text.Json.Nodes;
using System.Text.Json.Serialization.Metadata;

namespace CoreCriticalModStudio.Core;

/// <summary>
/// Immutable snapshot of a JSON object document that applies field-level byte edits while
/// preserving untouched formatting, whitespace, escaping, number spelling, BOM and trailing bytes.
/// </summary>
internal sealed class JsonFieldWriter
{
    private static readonly byte[] Utf8Bom = [0xEF, 0xBB, 0xBF];

    // Relaxed escaping avoids rewriting characters like '+' as '\u002B' in newly written
    // fragments (for example axis strings such as "+X"), while still escaping quotes and
    // control characters required by RFC 8259.
    private static readonly JsonWriterOptions FragmentWriterOptions = new()
    {
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
        Indented = false
    };

    private static readonly JsonSerializerOptions FragmentSerializerOptions = new()
    {
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
        WriteIndented = false,
        TypeInfoResolver = new DefaultJsonTypeInfoResolver()
    };

    private static readonly JsonSerializerOptions NewDocumentSerializerOptions = new()
    {
        Encoder = JavaScriptEncoder.UnsafeRelaxedJsonEscaping,
        WriteIndented = true,
        TypeInfoResolver = new DefaultJsonTypeInfoResolver()
    };

    private readonly byte[] originalBytes;
    private readonly ValueSpan rootSpan;
    private readonly Dictionary<JsonNode, ValueSpan> editableSpans = new(ReferenceEqualityComparer.Instance);

    // Saved baseline model; callers edit a DeepClone() so this snapshot remains immutable.
    public JsonObject Model { get; }

    private JsonFieldWriter(byte[] originalBytes, JsonObject model, ValueSpan rootSpan)
    {
        this.originalBytes = originalBytes;
        Model = model;
        this.rootSpan = rootSpan;
    }

    public static JsonFieldWriter Parse(byte[] bytes, string? documentName = null)
    {
        string label = documentName ?? "JSON document";
        int bomOffset = bytes.AsSpan().StartsWith(Utf8Bom) ? Utf8Bom.Length : 0;
        ReadOnlySpan<byte> payload = bytes.AsSpan(bomOffset);

        // Single Utf8JsonReader pass: validate duplicate decoded keys and record exact byte spans
        // before JsonNode.Parse runs, because JsonNode.Parse keeps the last duplicate key and
        // would silently disagree with the span map.
        var reader = new Utf8JsonReader(payload);
        if (!reader.Read() || reader.TokenType != JsonTokenType.StartObject)
            throw new InvalidDataException($"{label} must contain a JSON object.");

        ValueSpan rootSpan = ReadObject(ref reader, bomOffset, label);
        if (reader.Read())
            throw new InvalidDataException(
                $"{label} contains trailing content after the root object.");

        var model = JsonNode.Parse(payload) as JsonObject
            ?? throw new InvalidDataException($"{label} must contain a JSON object.");

        return new JsonFieldWriter(bytes, model, rootSpan);
    }

    public static JsonFieldWriter CreateNew(JsonObject model, string? documentName = null)
    {
        byte[] bytes = Encoding.UTF8.GetBytes(
            model.ToJsonString(NewDocumentSerializerOptions) + "\n");
        var candidate = Parse(bytes, documentName);
        if (!JsonNode.DeepEquals(candidate.Model, model))
            throw new InvalidDataException("Serialized JSON did not match the edited document.");
        return candidate;
    }

    public JsonObject CreateEditableModel()
    {
        var editable = Model.DeepClone().AsObject();
        RememberEditableSpans(editable, rootSpan);
        return editable;
    }

    private void RememberEditableSpans(JsonNode? node, ValueSpan span)
    {
        if (node is null) return;
        editableSpans[node] = span;
        if (node is JsonArray array)
            for (int i = 0; i < array.Count; i++) RememberEditableSpans(array[i], span.Items[i]);
        if (node is JsonObject obj)
            foreach (var member in span.Members) RememberEditableSpans(obj[member.Name], member.Value);
    }

    /// <summary>
    /// True when <paramref name="replacement"/> can take the place of
    /// <paramref name="existing"/> using only edits <see cref="Prepare"/> supports: no value
    /// changes between object, array and scalar. Arrays may insert and remove items.
    /// </summary>
    public static bool CanReplace(JsonNode? existing, JsonNode? replacement)
    {
        if (existing is JsonObject existingObject)
        {
            if (replacement is not JsonObject replacementObject) return false;
            foreach (var property in replacementObject)
            {
                bool existed = existingObject.TryGetPropertyValue(property.Key, out var old);
                if (existed && !CanReplace(old, property.Value)) return false;
            }
            return true;
        }
        if (existing is JsonArray) return replacement is JsonArray;
        return replacement is not JsonObject and not JsonArray;
    }

    public bool Matches(ReadOnlySpan<byte> diskBytes) =>
        originalBytes.AsSpan().SequenceEqual(diskBytes);

    public byte[] Bytes => originalBytes;

    /// <summary>
    /// Builds and validates a new snapshot for <paramref name="currentModel"/>, or returns null
    /// when there are no semantic changes to write.
    /// </summary>
    public JsonFieldWriter? Prepare(JsonObject currentModel, string? documentName = null)
    {
        if (JsonNode.DeepEquals(currentModel, Model))
            return null;

        var edits = new List<ByteEdit>();
        CollectEdits(Model, currentModel, rootSpan, edits);
        if (edits.Count == 0)
            return null;

        byte[] candidateBytes = ApplyEdits(originalBytes, edits);
        var candidate = Parse(candidateBytes, documentName);
        if (!JsonNode.DeepEquals(candidate.Model, currentModel))
            throw new InvalidDataException("Prepared JSON edit did not match the edited document.");

        candidate.RememberEditableSpans(currentModel, candidate.rootSpan);
        return candidate;
    }

    private void CollectEdits(
        JsonNode? saved,
        JsonNode? current,
        ValueSpan span,
        List<ByteEdit> edits)
    {
        ValueKind currentKind = GetNodeKind(current);
        if (currentKind != span.Kind)
        {
            // Nullable object fields in fit.json (such as donor_import, stock_summary and
            // accepted) transition cleanly between null and a JSON object record.
            if ((saved is null && current is JsonObject)
                || (saved is JsonObject && current is null))
            {
                edits.Add(new ByteEdit(span.Start, span.End, SerializeValue(current)));
                return;
            }
            throw new InvalidDataException(
                $"Changing a JSON {span.Kind} value to {currentKind} is not supported.");
        }

        switch (span.Kind)
        {
            case ValueKind.Scalar:
                if (!JsonNode.DeepEquals(saved, current))
                {
                    edits.Add(new ByteEdit(span.Start, span.End, SerializeValue(current)));
                }
                break;

            case ValueKind.Array:
                CollectArrayEdits((JsonArray)saved!, (JsonArray)current!, span, edits);
                break;

            case ValueKind.Object:
                CollectObjectEdits((JsonObject)saved!, (JsonObject)current!, span, edits);
                break;
        }
    }

    private void CollectArrayEdits(
        JsonArray saved,
        JsonArray current,
        ValueSpan span,
        List<ByteEdit> edits)
    {
        // Track surviving editable nodes by identity, so an insertion before an edited bone
        // cannot respell the untouched fields of that bone. Resolve identity anchors first;
        // a new duplicate must never consume a later original ahead of those anchors.
        // Exact-value matches within each gap also support whole-array clones.
        var oldIndices = new Dictionary<ValueSpan, int>();
        var equalItems = new Dictionary<string, Queue<int>>(StringComparer.Ordinal);
        for (int i = 0; i < saved.Count; i++)
        {
            oldIndices[span.Items[i]] = i;
            string key = saved[i]?.ToJsonString() ?? "null";
            if (!equalItems.TryGetValue(key, out var indices))
                equalItems[key] = indices = new Queue<int>();
            indices.Enqueue(i);
        }
        var anchors = new List<(int Old, int Current)>();
        int previous = -1;
        for (int i = 0; i < current.Count; i++)
        {
            if (current[i] is { } node && editableSpans.TryGetValue(node, out var itemSpan)
                && oldIndices.TryGetValue(itemSpan, out int originalIndex) && originalIndex > previous)
            {
                anchors.Add((originalIndex, i));
                previous = originalIndex;
            }
        }
        anchors.Add((saved.Count, current.Count));
        var matches = new List<(int Old, int Current)>();
        previous = -1;
        int nextCurrent = 0;
        foreach (var anchor in anchors)
        {
            for (int i = nextCurrent; i < anchor.Current; i++)
            {
                if (!equalItems.TryGetValue(current[i]?.ToJsonString() ?? "null", out var indices)) continue;
                while (indices.Count > 0 && indices.Peek() <= previous) indices.Dequeue();
                if (indices.Count == 0 || indices.Peek() >= anchor.Old) continue;
                previous = indices.Dequeue();
                matches.Add((previous, i));
            }
            matches.Add(anchor);
            previous = anchor.Old;
            nextCurrent = anchor.Current + 1;
        }
        var survives = new bool[saved.Count];
        var additions = new List<(int BeforeOld, JsonNode?[] Values)>();
        int oldStart = 0, currentStart = 0;
        foreach (var match in matches)
        {
            int oldCount = match.Old - oldStart;
            int newCount = match.Current - currentStart;
            if (oldCount == newCount)
            {
                for (int offset = 0; offset < oldCount; offset++)
                    PreserveItem(oldStart + offset, currentStart + offset);
            }
            else if (newCount > 0)
            {
                additions.Add((match.Old, current.Skip(currentStart).Take(newCount).ToArray()));
            }
            if (match.Old < saved.Count) PreserveItem(match.Old, match.Current);
            oldStart = match.Old + 1;
            currentStart = match.Current + 1;
        }

        bool laterSurvivor = false;
        for (int i = saved.Count - 1; i >= 0; i--)
        {
            var item = span.Items[i];
            if (!survives[i]) edits.Add(new ByteEdit(item.Start, item.End, []));
            if (i < saved.Count - 1 && !(survives[i] && laterSurvivor))
            {
                int comma = FindCommaBetween(originalBytes, item.End, span.Items[i + 1].Start);
                edits.Add(new ByteEdit(comma, comma + 1, []));
            }
            laterSurvivor |= survives[i];
        }
        foreach (var addition in additions)
        {
            bool append = addition.BeforeOld == saved.Count;
            int position = append ? span.End - 1 : span.Items[addition.BeforeOld].Start;
            string text = string.Join(",", addition.Values.Select(value =>
                Encoding.UTF8.GetString(SerializeValue(value))));
            // A surviving original comma separates the previous original from this group.
            // Before an anchor the new group supplies its trailing comma; at the end it
            // supplies a leading comma only when an original value survives.
            text = append ? (laterSurvivor ? "," : "") + text : text + ",";
            edits.Add(new ByteEdit(position, position, Encoding.UTF8.GetBytes(text)));
        }

        void PreserveItem(int oldIndex, int currentIndex)
        {
            survives[oldIndex] = true;
            var item = span.Items[oldIndex];
            if (GetNodeKind(current[currentIndex]) != item.Kind)
                edits.Add(new ByteEdit(item.Start, item.End, SerializeValue(current[currentIndex])));
            else
                CollectEdits(saved[oldIndex], current[currentIndex], item, edits);
        }
    }

    private void CollectObjectEdits(
        JsonObject saved,
        JsonObject current,
        ValueSpan span,
        List<ByteEdit> edits)
    {
        int memberCount = span.Members.Count;
        bool[] survives = new bool[memberCount];
        for (int i = 0; i < memberCount; i++)
        {
            survives[i] = current.ContainsKey(span.Members[i].Name);
        }

        bool[] hasLaterSurvivor = new bool[memberCount];
        bool seenLaterSurvivor = false;
        for (int i = memberCount - 1; i >= 0; i--)
        {
            hasLaterSurvivor[i] = seenLaterSurvivor;
            if (survives[i])
            {
                seenLaterSurvivor = true;
            }
        }

        bool anySurvivor = seenLaterSurvivor;

        for (int i = 0; i < memberCount; i++)
        {
            MemberSpan member = span.Members[i];
            if (survives[i])
            {
                CollectEdits(saved[member.Name], current[member.Name], member.Value, edits);
            }
            else
            {
                // Delete only the removed member's property-name-through-value span so surrounding
                // whitespace stays untouched.
                edits.Add(new ByteEdit(member.NameStart, member.Value.End, Array.Empty<byte>()));
            }

            if (i < memberCount - 1)
            {
                // Retain the comma between original member i and i+1 only when member i survives
                // and at least one later original member survives; otherwise remove that comma
                // byte alone.
                bool retainComma = survives[i] && hasLaterSurvivor[i];
                if (!retainComma)
                {
                    int commaIndex = FindCommaBetween(
                        originalBytes,
                        member.Value.End,
                        span.Members[i + 1].NameStart);
                    edits.Add(new ByteEdit(commaIndex, commaIndex + 1, Array.Empty<byte>()));
                }
            }
        }

        var additions = new List<KeyValuePair<string, JsonNode?>>();
        foreach (var property in current)
        {
            if (!saved.ContainsKey(property.Key))
            {
                additions.Add(property);
            }
        }

        if (additions.Count > 0)
        {
            // Append new name:value pairs immediately before the original closing brace so
            // existing whitespace before '}' stays in place.
            int closeBraceIndex = span.End - 1;
            byte[] additionBytes = SerializeAddedMembers(additions, prependComma: anySurvivor);
            edits.Add(new ByteEdit(closeBraceIndex, closeBraceIndex, additionBytes));
        }
    }

    private static ValueSpan ReadValue(ref Utf8JsonReader reader, int bomOffset, string label)
    {
        return reader.TokenType switch
        {
            JsonTokenType.StartObject => ReadObject(ref reader, bomOffset, label),
            JsonTokenType.StartArray => ReadArray(ref reader, bomOffset, label),
            JsonTokenType.String or JsonTokenType.Number or JsonTokenType.True
                or JsonTokenType.False or JsonTokenType.Null =>
                ValueSpan.Scalar(
                    checked((int)reader.TokenStartIndex) + bomOffset,
                    checked((int)reader.BytesConsumed) + bomOffset),
            _ => throw new InvalidDataException($"{label} contains an unexpected JSON token.")
        };
    }

    private static ValueSpan ReadObject(ref Utf8JsonReader reader, int bomOffset, string label)
    {
        int start = checked((int)reader.TokenStartIndex) + bomOffset;
        var members = new List<MemberSpan>();
        var seenNames = new HashSet<string>(StringComparer.Ordinal);

        while (reader.Read())
        {
            if (reader.TokenType == JsonTokenType.EndObject)
            {
                int end = checked((int)reader.BytesConsumed) + bomOffset;
                return ValueSpan.Object(start, end, members);
            }

            if (reader.TokenType != JsonTokenType.PropertyName)
                throw new InvalidDataException(
                    $"{label} contains an unexpected token in an object.");

            string name = reader.GetString()!;
            if (!seenNames.Add(name))
                throw new InvalidDataException($"{label} contains duplicate property '{name}'.");

            int nameStart = checked((int)reader.TokenStartIndex) + bomOffset;
            if (!reader.Read())
                throw new InvalidDataException($"{label} ended unexpectedly inside an object.");

            ValueSpan value = ReadValue(ref reader, bomOffset, label);
            members.Add(new MemberSpan(name, nameStart, value));
        }

        throw new InvalidDataException($"{label} ended unexpectedly before closing an object.");
    }

    private static ValueSpan ReadArray(ref Utf8JsonReader reader, int bomOffset, string label)
    {
        int start = checked((int)reader.TokenStartIndex) + bomOffset;
        var items = new List<ValueSpan>();

        while (reader.Read())
        {
            if (reader.TokenType == JsonTokenType.EndArray)
            {
                int end = checked((int)reader.BytesConsumed) + bomOffset;
                return ValueSpan.Array(start, end, items);
            }

            items.Add(ReadValue(ref reader, bomOffset, label));
        }

        throw new InvalidDataException($"{label} ended unexpectedly before closing an array.");
    }

    private static ValueKind GetNodeKind(JsonNode? node) => node switch
    {
        JsonObject => ValueKind.Object,
        JsonArray => ValueKind.Array,
        _ => ValueKind.Scalar
    };

    private static int FindCommaBetween(byte[] bytes, int start, int end)
    {
        int commaIndex = -1;
        for (int i = start; i < end; i++)
        {
            if (bytes[i] == (byte)',')
            {
                if (commaIndex >= 0)
                    throw new InvalidDataException("Found multiple commas between JSON items.");
                commaIndex = i;
            }
        }

        if (commaIndex < 0)
            throw new InvalidDataException("Missing comma between JSON items.");

        return commaIndex;
    }

    private static byte[] SerializeValue(JsonNode? value)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using (var writer = new Utf8JsonWriter(buffer, FragmentWriterOptions))
        {
            WriteNode(writer, value);
        }

        return buffer.WrittenSpan.ToArray();
    }

    private static byte[] SerializeAddedMembers(
        IReadOnlyList<KeyValuePair<string, JsonNode?>> additions,
        bool prependComma)
    {
        var buffer = new ArrayBufferWriter<byte>();
        using (var writer = new Utf8JsonWriter(buffer, FragmentWriterOptions))
        {
            writer.WriteStartObject();
            foreach (var addition in additions)
            {
                writer.WritePropertyName(addition.Key);
                WriteNode(writer, addition.Value);
            }

            writer.WriteEndObject();
        }

        // Strip the temporary outer '{' and '}' so only the compact "name":value pairs remain.
        ReadOnlySpan<byte> inner = buffer.WrittenSpan.Slice(1, buffer.WrittenCount - 2);
        if (!prependComma)
            return inner.ToArray();

        byte[] result = new byte[inner.Length + 1];
        result[0] = (byte)',';
        inner.CopyTo(result.AsSpan(1));
        return result;
    }

    private static void WriteNode(Utf8JsonWriter writer, JsonNode? value)
    {
        if (value is null)
        {
            writer.WriteNullValue();
            return;
        }

        value.WriteTo(writer, FragmentSerializerOptions);
    }

    private static byte[] ApplyEdits(byte[] source, List<ByteEdit> edits)
    {
        edits.Sort(static (left, right) =>
        {
            int byStart = left.Start.CompareTo(right.Start);
            return byStart != 0 ? byStart : left.End.CompareTo(right.End);
        });

        int outputLength = source.Length;
        int previousEnd = 0;
        foreach (var edit in edits)
        {
            if (edit.Start < previousEnd || edit.End < edit.Start || edit.End > source.Length)
                throw new InvalidDataException("Computed JSON byte edits overlap or exceed bounds.");

            outputLength += edit.Replacement.Length - (edit.End - edit.Start);
            previousEnd = edit.End;
        }

        byte[] result = new byte[outputLength];
        int readOffset = 0;
        int writeOffset = 0;
        foreach (var edit in edits)
        {
            int unchangedLength = edit.Start - readOffset;
            if (unchangedLength > 0)
            {
                Buffer.BlockCopy(source, readOffset, result, writeOffset, unchangedLength);
                writeOffset += unchangedLength;
            }

            if (edit.Replacement.Length > 0)
            {
                Buffer.BlockCopy(
                    edit.Replacement,
                    0,
                    result,
                    writeOffset,
                    edit.Replacement.Length);
                writeOffset += edit.Replacement.Length;
            }

            readOffset = edit.End;
        }

        int trailingLength = source.Length - readOffset;
        if (trailingLength > 0)
        {
            Buffer.BlockCopy(source, readOffset, result, writeOffset, trailingLength);
        }

        return result;
    }

    private enum ValueKind
    {
        Object,
        Array,
        Scalar
    }

    private readonly record struct ByteEdit(int Start, int End, byte[] Replacement);

    private readonly record struct MemberSpan(string Name, int NameStart, ValueSpan Value);

    private sealed class ValueSpan
    {
        private static readonly IReadOnlyList<MemberSpan> EmptyMembers = System.Array.Empty<MemberSpan>();
        private static readonly IReadOnlyList<ValueSpan> EmptyItems = System.Array.Empty<ValueSpan>();

        public ValueKind Kind { get; }
        public int Start { get; }
        public int End { get; }
        public IReadOnlyList<MemberSpan> Members { get; }
        public IReadOnlyList<ValueSpan> Items { get; }

        private ValueSpan(
            ValueKind kind,
            int start,
            int end,
            IReadOnlyList<MemberSpan> members,
            IReadOnlyList<ValueSpan> items)
        {
            Kind = kind;
            Start = start;
            End = end;
            Members = members;
            Items = items;
        }

        public static ValueSpan Scalar(int start, int end) =>
            new(ValueKind.Scalar, start, end, EmptyMembers, EmptyItems);

        public static ValueSpan Object(int start, int end, IReadOnlyList<MemberSpan> members) =>
            new(ValueKind.Object, start, end, members, EmptyItems);

        public static ValueSpan Array(int start, int end, IReadOnlyList<ValueSpan> items) =>
            new(ValueKind.Array, start, end, EmptyMembers, items);
    }
}
