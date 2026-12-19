package main

import (
	"crypto/rand"
	"encoding/binary"
	"math/big"
	"time"
)

const crockford = "0123456789ABCDEFGHJKMNPQRSTVWXYZ"

// newPublicID 生成返回给客户端的公开反馈 ID："fb_" + 26 位 Crockford Base32。
// 采用 ULID 布局：前 48 位为毫秒时间戳，其余 80 位为随机数——
// 既不可反推自增序列，又可按时间粗略排序（来源：cloud-feedback-server.md §3
// 「public_id 是返回给客户端的随机 ID，避免暴露自增序列」）。
func newPublicID(now time.Time) string {
	var raw [16]byte
	millis := uint64(now.UTC().UnixMilli()) & 0xFFFFFFFFFFFF
	raw[0] = byte(millis >> 40)
	raw[1] = byte(millis >> 32)
	raw[2] = byte(millis >> 24)
	raw[3] = byte(millis >> 16)
	raw[4] = byte(millis >> 8)
	raw[5] = byte(millis)
	if _, err := rand.Read(raw[6:]); err != nil {
		// crypto/rand 失败实际不可达；退回纳秒填充，保证不 panic、仍是唯一性可接受的 ID。
		binary.BigEndian.PutUint64(raw[8:], uint64(now.UTC().UnixNano()))
	}
	return "fb_" + encodeCrockford(raw)
}

// encodeCrockford 把 128 位原始值编码为 26 个 Crockford Base32 字符
// （26*5=130 位，高位补 2 个 0）。
func encodeCrockford(raw [16]byte) string {
	value := new(big.Int).SetBytes(raw[:])
	out := make([]byte, 26)
	mask := big.NewInt(31)
	tmp := new(big.Int)
	for i := 25; i >= 0; i-- {
		tmp.And(value, mask)
		out[i] = crockford[tmp.Int64()]
		value.Rsh(value, 5)
	}
	return string(out)
}
