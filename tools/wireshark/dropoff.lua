-- Wireshark dissector for the DropOff protocol (docs/protocol.md).
-- Load it with:  wireshark -X lua_script:tools/wireshark/dropoff.lua
-- or copy it to ~/.local/lib/wireshark/plugins/. Display filters: dropoff, dropoff_discovery

local TRANSFER_PORT = 45455
local DISCOVERY_PORT = 45454
local MAX_OFFER_LEN = 1 + 4 + 256 + 31   -- type, transfer_id, name line, size line
local CHUNK_MAX_LEN = 16384

local OFFER, ACCEPT, DECLINE, SUCCESS, ERROR = 1, 2, 3, 4, 5
local DISCOVER, ANNOUNCE, FINISH, CANCEL, CHUNK = 6, 7, 8, 9, 10
local PAIR = 11

-- Messages each side may send
local from_sender = {
    [OFFER] = true, [CHUNK] = true, [FINISH] = true, [CANCEL] = true, [PAIR] = true,
}
local from_receiver = {
    [ACCEPT] = true, [DECLINE] = true, [SUCCESS] = true, [ERROR] = true, [CANCEL] = true,
}

local type_names = {
    [OFFER] = "OFFER", [ACCEPT] = "ACCEPT", [DECLINE] = "DECLINE", [SUCCESS] = "SUCCESS",
    [ERROR] = "ERROR", [DISCOVER] = "DISCOVER", [ANNOUNCE] = "ANNOUNCE", [FINISH] = "FINISH",
    [CANCEL] = "CANCEL", [CHUNK] = "CHUNK",
    [PAIR] = "PAIR",
}
local reason_names = {
    [1] = "HASH_MISMATCH", [2] = "DISK_FULL", [3] = "BAD_REQUEST", [4] = "INTERNAL",
}

-- Transfer messages over TCP
local transfer = Proto("dropoff", "DropOff transfer")
local t = transfer.fields
t.message = ProtoField.none("dropoff.message", "Message")
t.type = ProtoField.uint8("dropoff.type", "Type", base.DEC, type_names)
t.transfer_id = ProtoField.uint32("dropoff.transfer_id", "Transfer ID", base.HEX)
t.filename = ProtoField.string("dropoff.filename", "Filename")
t.nickname = ProtoField.string("dropoff.nickname", "Pairing host")
t.size = ProtoField.string("dropoff.size", "File size (bytes)")
t.chunk_length = ProtoField.uint32("dropoff.chunk_length", "Chunk length")
t.data = ProtoField.bytes("dropoff.data", "Data")
t.sha256 = ProtoField.bytes("dropoff.sha256", "SHA-256")
t.reason = ProtoField.uint8("dropoff.reason", "Reason", base.DEC, reason_names)

-- Index of the next "\n" at or after from, or nil
local function find_newline(tvb, from, limit)
    for i = from, math.min(tvb:len(), limit) - 1 do
        if tvb(i, 1):uint() == 0x0a then
            return i
        end
    end
    return nil
end

-- Length of the message at offset; nil when more bytes are needed, -1 if it is not DropOff
local function message_length(tvb, offset, allowed)
    local available = tvb:len() - offset
    local kind = tvb(offset, 1):uint()
    if not allowed[kind] then
        return -1
    elseif kind == ACCEPT or kind == DECLINE or kind == SUCCESS then
        return 1
    elseif kind == ERROR then
        return 2
    elseif kind == CANCEL then
        return 5
    elseif kind == FINISH then
        return 33
    elseif kind == PAIR then
        local limit = offset + 34  -- type, up to 32 nickname bytes, newline
        local nickname_end = find_newline(tvb, offset + 1, limit)
        if nickname_end then
            return nickname_end - offset + 1
        end
        return available >= 34 and -1 or nil
    elseif kind == CHUNK then
        if available < 5 then
            return nil
        end
        local chunk_length = tvb(offset + 1, 4):uint()
        if chunk_length == 0 or chunk_length > CHUNK_MAX_LEN then
            return -1
        end
        return 5 + chunk_length
    elseif kind == OFFER then
        local limit = offset + MAX_OFFER_LEN
        local name_end = find_newline(tvb, offset + 5, limit)
        local size_end = name_end and find_newline(tvb, name_end + 1, limit)
        if size_end then
            return size_end - offset + 1
        end
        return available >= MAX_OFFER_LEN and -1 or nil
    end
    return -1
end

-- Add one complete message to the tree; returns its Info column text
local function add_message(tvb, offset, length, tree)
    local kind = tvb(offset, 1):uint()
    local name = type_names[kind]
    local item = tree:add(t.message, tvb(offset, length))
    item:set_text(name)
    item:add(t.type, tvb(offset, 1))

    if kind == OFFER then
        local name_end = find_newline(tvb, offset + 5, offset + length)
        local filename = tvb(offset + 5, name_end - offset - 5)
        local size = tvb(name_end + 1, offset + length - name_end - 2)
        item:add(t.transfer_id, tvb(offset + 1, 4))
        item:add(t.filename, filename)
        item:add(t.size, size)
        return string.format("OFFER %s (%s bytes)", filename:string(), size:string())
    elseif kind == PAIR then
        local nickname = tvb(offset + 1, length - 2)
        item:add(t.nickname, nickname)
        return "PAIR " .. nickname:string()
    elseif kind == CHUNK then
        local chunk_length = tvb(offset + 1, 4):uint()
        item:add(t.chunk_length, tvb(offset + 1, 4))
        if chunk_length > 0 then
            item:add(t.data, tvb(offset + 5, chunk_length))
        end
        return string.format("CHUNK %d bytes", chunk_length)
    elseif kind == FINISH then
        item:add(t.sha256, tvb(offset + 1, 32))
    elseif kind == CANCEL then
        item:add(t.transfer_id, tvb(offset + 1, 4))
    elseif kind == ERROR then
        local reason = tvb(offset + 1, 1):uint()
        item:add(t.reason, tvb(offset + 1, 1))
        return "ERROR " .. (reason_names[reason] or tostring(reason))
    end
    return name
end

function transfer.dissector(tvb, pinfo, tree)
    local offset = 0
    local summary = {}
    local subtree = nil
    local need_more = false
    local allowed = pinfo.dst_port == TRANSFER_PORT and from_sender or from_receiver

    if tvb:len() < tvb:reported_len() then
        return 0                                -- cut short by the capture (snaplen)
    end

    while offset < tvb:len() do
        local length = message_length(tvb, offset, allowed)
        if length == -1 then
            break                               -- capture started mid-stream
        end
        if length == nil or offset + length > tvb:len() then
            pinfo.desegment_offset = offset
            pinfo.desegment_len = length and (offset + length - tvb:len()) or DESEGMENT_ONE_MORE_SEGMENT
            need_more = true
            break
        end

        subtree = subtree or tree:add(transfer, tvb())
        table.insert(summary, add_message(tvb, offset, length, subtree))
        offset = offset + length
    end

    if #summary == 0 then
        return need_more and tvb:len() or 0     -- 0 lets Wireshark show it as plain data
    end
    pinfo.cols.protocol = "DropOff"
    local text = table.concat(summary, ", ")
    if pinfo.private.dropoff_info then
        pinfo.cols.info:append(", " .. text)    -- more messages in this frame (TCP fences the column)
    else
        pinfo.cols.info = text
    end
    pinfo.private.dropoff_info = "1"
    return tvb:len()
end

-- Discovery datagrams over UDP
local discovery = Proto("dropoff_discovery", "DropOff discovery")
local d = discovery.fields
d.type = ProtoField.uint8("dropoff_discovery.type", "Type", base.DEC, type_names)
d.discovery_id = ProtoField.uint32("dropoff_discovery.discovery_id", "Discovery ID", base.HEX)
d.device_id = ProtoField.bytes("dropoff_discovery.device_id", "Device ID")
d.tcp_port = ProtoField.uint16("dropoff_discovery.tcp_port", "TCP port")
d.nick_len = ProtoField.uint8("dropoff_discovery.nick_len", "Nickname length")
d.nickname = ProtoField.string("dropoff_discovery.nickname", "Nickname")

function discovery.dissector(tvb, pinfo, tree)
    if tvb:len() < 5 then
        return 0
    end
    local kind = tvb(0, 1):uint()
    if kind ~= DISCOVER and kind ~= ANNOUNCE then
        return 0
    end

    pinfo.cols.protocol = "DropOff"
    local item = tree:add(discovery, tvb())
    item:add(d.type, tvb(0, 1))
    item:add(d.discovery_id, tvb(1, 4))
    local info = string.format("DISCOVER id=%08x", tvb(1, 4):uint())

    if kind == ANNOUNCE and tvb:len() >= 24 then
        local nick_len = tvb(23, 1):uint()
        item:add(d.device_id, tvb(5, 16))
        item:add(d.tcp_port, tvb(21, 2))
        item:add(d.nick_len, tvb(23, 1))
        if tvb:len() >= 24 + nick_len then
            item:add(d.nickname, tvb(24, nick_len))
            info = string.format("ANNOUNCE %s, port %d", tvb(24, nick_len):string(), tvb(21, 2):uint())
        end
    end

    pinfo.cols.info = info
    return tvb:len()
end

DissectorTable.get("tcp.port"):add(TRANSFER_PORT, transfer)
DissectorTable.get("udp.port"):add(DISCOVERY_PORT, discovery)
