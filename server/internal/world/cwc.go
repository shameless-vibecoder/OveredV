// SPDX-License-Identifier: MIT
package world

import (
	"crypto/aes"
	"crypto/cipher"
	"crypto/subtle"
	"encoding/binary"
	"errors"
	"math/big"
)

var errPacket = errors.New("invalid authenticated packet")

// reduce127 deliberately preserves the noncanonical representation of zero, p.
func reduce127(n *big.Int) *big.Int {
	p := new(big.Int).Sub(new(big.Int).Lsh(big.NewInt(1), 127), big.NewInt(1))
	for n.BitLen() > 127 {
		hi := new(big.Int).Rsh(new(big.Int).Set(n), 127)
		n.And(n, p)
		n.Add(n, hi)
	}
	return n
}
func cwcCipher(key, nonce []byte) (cipher.Block, error) {
	if len(key) != 16 || len(nonce) != 11 {
		return nil, errPacket
	}
	return aes.NewCipher(key)
}
func cwcCTR(b cipher.Block, nonce, src []byte) []byte {
	var y, stream [16]byte
	y[0] = 0x80
	copy(y[1:12], nonce)
	out := make([]byte, len(src))
	for off, i := 0, uint32(1); off < len(src); off, i = off+16, i+1 {
		binary.BigEndian.PutUint32(y[12:], i)
		b.Encrypt(stream[:], y[:])
		for j := 0; j < 16 && off+j < len(src); j++ {
			out[off+j] = src[off+j] ^ stream[j]
		}
	}
	return out
}
func cwcTag(b cipher.Block, nonce, aad, ct []byte) []byte {
	var seed, zbytes [16]byte
	seed[0] = 0xc0
	b.Encrypt(zbytes[:], seed[:])
	zbytes[0] &= 0x7f
	z := new(big.Int).SetBytes(zbytes[:])
	h := new(big.Int)
	for _, data := range [][]byte{aad, ct} {
		for off := 0; off < len(data); off += 12 {
			var block, swapped [12]byte
			copy(block[:], data[off:min(off+12, len(data))])
			for j := 0; j < 12; j += 4 {
				for k := 0; k < 4; k++ {
					swapped[j+k] = block[j+3-k]
				}
			}
			h.Add(h, new(big.Int).SetBytes(swapped[:]))
			h.Mul(h, z)
			reduce127(h)
		}
	}
	h.Add(h, new(big.Int).Lsh(new(big.Int).SetUint64(uint64(len(aad))), 64))
	h.Add(h, new(big.Int).SetUint64(uint64(len(ct))))
	reduce127(h)
	var hb, mask, y, tag [16]byte
	h.FillBytes(hb[:])
	b.Encrypt(tag[:], hb[:])
	y[0] = 0x80
	copy(y[1:12], nonce)
	b.Encrypt(mask[:], y[:])
	for i := range tag {
		tag[i] ^= mask[i]
	}
	return tag[:]
}
func cwcSeal(key, nonce, aad, pt []byte) ([]byte, []byte, error) {
	b, e := cwcCipher(key, nonce)
	if e != nil {
		return nil, nil, e
	}
	ct := cwcCTR(b, nonce, pt)
	return ct, cwcTag(b, nonce, aad, ct), nil
}
func cwcOpen(key, nonce, aad, ct, tag []byte) ([]byte, error) {
	b, e := cwcCipher(key, nonce)
	if e != nil {
		return nil, e
	}
	if subtle.ConstantTimeCompare(cwcTag(b, nonce, aad, ct), tag) != 1 {
		return nil, errPacket
	}
	return cwcCTR(b, nonce, ct), nil
}

func OpenClientPacket(key, p []byte) (sessionID uint64, authFlag byte, npID, fsdp []byte, err error) {
	if len(p) < 36 {
		err = errPacket
		return
	}
	aad := append(append(append([]byte{}, p[8:19]...), p[:8]...), p[35])
	var pt []byte
	pt, err = cwcOpen(key, p[8:19], aad, p[36:], p[19:35])
	if err != nil {
		return
	}
	if p[35] != 0 {
		if len(pt) < 16 {
			err = errPacket
			return
		}
		npID = pt[:16]
		pt = pt[16:]
	}
	return binary.BigEndian.Uint64(p), p[35], npID, pt, nil
}
func SealServerPacket(key, nonce, fsdp []byte) ([]byte, error) {
	ct, tag, e := cwcSeal(key, nonce, nonce, fsdp)
	if e != nil {
		return nil, e
	}
	p := append([]byte{}, nonce...)
	p = append(p, tag...)
	return append(p, ct...), nil
}
func OpenServerPacket(key, p []byte) ([]byte, error) {
	if len(p) < 27 {
		return nil, errPacket
	}
	return cwcOpen(key, p[:11], p[:11], p[27:], p[11:27])
}

// SealClientPacket is also useful for protocol probes and independent clients.
func SealClientPacket(key, nonce []byte, sessionID uint64, authFlag byte, npID, fsdp []byte) ([]byte, error) {
	p := make([]byte, 36)
	binary.BigEndian.PutUint64(p, sessionID)
	if len(nonce) != 11 {
		return nil, errPacket
	}
	copy(p[8:19], nonce)
	p[35] = authFlag
	pt := append([]byte{}, fsdp...)
	if authFlag != 0 {
		if len(npID) != 16 {
			return nil, errPacket
		}
		pt = append(append([]byte{}, npID...), pt...)
	}
	aad := append(append(append([]byte{}, nonce...), p[:8]...), authFlag)
	ct, tag, e := cwcSeal(key, nonce, aad, pt)
	if e != nil {
		return nil, e
	}
	copy(p[19:35], tag)
	return append(p, ct...), nil
}
