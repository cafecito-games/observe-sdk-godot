// Copyright (c) 2026 Cafecito Games LLC
// SPDX-License-Identifier: MIT

// Probe the Go standard library only. No SDK or server internals.
package main

import (
	"debug/dwarf"
	"debug/pe"
	"fmt"
	"os"
	"strconv"
)

func main() {
	f, err := pe.Open(os.Args[1])
	if err != nil {
		panic(err)
	}
	defer f.Close()
	base := f.OptionalHeader.(*pe.OptionalHeader64).ImageBase
	fmt.Printf("%s: machine=%x base=%#x .debug_info=%v\n", os.Args[1], f.Machine, base, f.Section(".debug_info") != nil)
	if f.Machine != pe.IMAGE_FILE_MACHINE_AMD64 {
		panic("wrong machine")
	}
	if len(os.Args) == 2 {
		if f.Section(".debug_info") != nil {
			panic("stripped image contains DWARF")
		}
		return
	}
	d, err := f.DWARF()
	if err != nil {
		panic(err)
	}
	for _, arg := range os.Args[2:] {
		rva, err := strconv.ParseUint(arg, 0, 64)
		if err != nil {
			panic(err)
		}
		pc := base + rva
		cu, err := d.Reader().SeekPC(pc)
		if err != nil {
			panic(err)
		}
		lines, err := d.LineReader(cu)
		if err != nil {
			panic(err)
		}
		var line dwarf.LineEntry
		if err := lines.SeekPC(pc, &line); err != nil {
			panic(err)
		}
		fmt.Printf("RVA=%#x VA=%#x %s:%d\n", rva, pc, line.File.Name, line.Line)
	}
}
