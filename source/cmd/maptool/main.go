package main

import (
	"bufio"
	"bytes"
	"compress/flate"
	"compress/zlib"
	"crypto/sha256"
	"encoding/binary"
	"errors"
	"flag"
	"fmt"
	"hash/adler32"
	"io"
	"math"
	"os"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
)

const (
	markerCount   = 32
	markerSize    = 12
	tagOther      = 0
	tagCapturable = 1
	tagStart      = 2
	tagSentinel   = 3
)

type Marker struct {
	Index int
	X     int
	Y     int
	Tag   int
}

type Stream struct {
	Offset         int
	CompressedSize int
	Raw            []byte
	Data           []byte
}

type MapFile struct {
	Path          string
	Data          []byte
	Header        []byte
	HeaderSize    int
	MapSize       int
	MaxPlayers    int
	MaxPlayersOff int
	Streams       []Stream
	MarkerOffset  int
	Markers       []Marker
}

func main() {
	if err := run(os.Args[1:]); err != nil {
		fmt.Fprintln(os.Stderr, "ERROR:", err)
		os.Exit(1)
	}
}

func run(args []string) error {
	if len(args) == 0 {
		return interactive()
	}

	switch args[0] {
	case "analyze", "analyse", "inspect":
		if len(args) != 2 {
			return errors.New("usage: maptool analyze <map.slm>")
		}
		m, err := loadMap(args[1])
		if err != nil {
			return err
		}
		printAnalysis(m)
		return nil

	case "customize", "customise", "convert":
		fs := flag.NewFlagSet("customize", flag.ContinueOnError)
		players := fs.Int("players", 7, "target total players (2-7)")
		in := fs.String("in", "", "input .slm map")
		out := fs.String("out", "", "output .slm map")
		add := fs.String("add", "", "comma-separated marker indexes to convert, for example 1,3,4")
		force := fs.Bool("force", false, "replace the output file if it already exists")
		if err := fs.Parse(args[1:]); err != nil {
			return err
		}
		if *in == "" || *out == "" {
			return errors.New("usage: maptool customize -players 7 -in <map.slm> -out <new-map.slm> [-add 1,3,4] [-force]")
		}
		var explicit []int
		if strings.TrimSpace(*add) != "" {
			var err error
			explicit, err = parseIndexList(*add)
			if err != nil {
				return err
			}
		}
		return customizeFile(*in, *out, *players, explicit, *force)

	case "help", "-h", "--help":
		printUsage()
		return nil
	default:
		printUsage()
		return fmt.Errorf("unknown command %q", args[0])
	}
}

func printUsage() {
	fmt.Println("Stronghold Legends map analyzer/customizer")
	fmt.Println()
	fmt.Println("  maptool.exe")
	fmt.Println("      Interactive mode: analyze a map, then customize it.")
	fmt.Println()
	fmt.Println("  maptool.exe analyze <map.slm>")
	fmt.Println("      Show maxplayers, map size, streams, starts, and candidate markers.")
	fmt.Println()
	fmt.Println("  maptool.exe customize -players 7 -in <map.slm> -out <new-map.slm>")
	fmt.Println("      Automatically choose the best-spaced extra estate markers.")
	fmt.Println()
	fmt.Println("  maptool.exe customize -players 7 -in <map.slm> -out <new-map.slm> -add 1,3,4")
	fmt.Println("      Convert exactly the listed marker indexes to player starts.")
}

func interactive() error {
	reader := bufio.NewReader(os.Stdin)
	fmt.Println("Stronghold Legends map analyzer/customizer")
	fmt.Println("Create the map and its border in the editor first, save it, then use this tool.")
	fmt.Print("Map .slm path: ")
	path, err := readLine(reader)
	if err != nil {
		return err
	}
	path = strings.Trim(strings.TrimSpace(path), "\"")
	if path == "" {
		return errors.New("no map path entered")
	}

	m, err := loadMap(path)
	if err != nil {
		return err
	}
	printAnalysis(m)

	fmt.Print("Target total players [7]: ")
	targetText, err := readLine(reader)
	if err != nil {
		return err
	}
	target := 7
	if strings.TrimSpace(targetText) != "" {
		target, err = strconv.Atoi(strings.TrimSpace(targetText))
		if err != nil {
			return fmt.Errorf("bad player count: %w", err)
		}
	}

	defaultOut := defaultOutputPath(path, target)
	fmt.Printf("Output .slm path [%s]: ", defaultOut)
	out, err := readLine(reader)
	if err != nil {
		return err
	}
	out = strings.Trim(strings.TrimSpace(out), "\"")
	if out == "" {
		out = defaultOut
	}

	fmt.Print("Marker indexes to add, or blank for automatic best spacing: ")
	addText, err := readLine(reader)
	if err != nil {
		return err
	}
	var explicit []int
	if strings.TrimSpace(addText) != "" {
		explicit, err = parseIndexList(addText)
		if err != nil {
			return err
		}
	}

	force := false
	if _, err := os.Stat(out); err == nil {
		fmt.Printf("Output already exists. Replace it? [y/N]: ")
		answer, err := readLine(reader)
		if err != nil {
			return err
		}
		force = strings.EqualFold(strings.TrimSpace(answer), "y") ||
			strings.EqualFold(strings.TrimSpace(answer), "yes")
		if !force {
			return errors.New("cancelled; output was not replaced")
		}
	}

	return customizeFile(path, out, target, explicit, force)
}

func readLine(reader *bufio.Reader) (string, error) {
	line, err := reader.ReadString('\n')
	if err != nil && !errors.Is(err, io.EOF) {
		return "", err
	}
	return strings.TrimRight(line, "\r\n"), nil
}

func defaultOutputPath(in string, target int) string {
	dir := filepath.Dir(in)
	base := filepath.Base(in)
	ext := filepath.Ext(base)
	stem := strings.TrimSuffix(base, ext)
	return filepath.Join(dir, fmt.Sprintf("%s_%d%s", stem, target, ext))
}

func parseIndexList(text string) ([]int, error) {
	parts := strings.Split(text, ",")
	result := make([]int, 0, len(parts))
	seen := map[int]bool{}
	for _, part := range parts {
		part = strings.TrimSpace(part)
		if part == "" {
			continue
		}
		n, err := strconv.Atoi(part)
		if err != nil {
			return nil, fmt.Errorf("bad marker index %q", part)
		}
		if seen[n] {
			return nil, fmt.Errorf("duplicate marker index %d", n)
		}
		seen[n] = true
		result = append(result, n)
	}
	return result, nil
}

func loadMap(path string) (*MapFile, error) {
	data, err := os.ReadFile(path)
	if err != nil {
		return nil, err
	}
	return parseMap(path, data)
}

func parseMap(path string, data []byte) (*MapFile, error) {
	if len(data) < 64 {
		return nil, errors.New("file is too small to be a Stronghold Legends .slm map")
	}

	mapSize, _, err := findHeaderValue(data, "mapsize")
	if err != nil {
		return nil, err
	}
	maxPlayers, maxPlayersOff, err := findHeaderValue(data, "maxplayers")
	if err != nil {
		return nil, err
	}

	headerSize, streams, err := findStreams(data)
	if err != nil {
		return nil, err
	}
	if len(streams) != 3 {
		return nil, fmt.Errorf("expected 3 zlib streams, found %d", len(streams))
	}
	for i, stream := range streams {
		if len(stream.Data) < 4 || !bytes.Equal(stream.Data[:4], []byte{0x1e, 0xab, 0xa1, 0x5c}) {
			return nil, fmt.Errorf("stream %d does not start with the expected 5ca1ab1e block magic", i)
		}
	}

	markerOffset, markers, err := findMarkers(streams[0].Data, mapSize)
	if err != nil {
		return nil, err
	}

	return &MapFile{
		Path:          path,
		Data:          data,
		Header:        data[:headerSize],
		HeaderSize:    headerSize,
		MapSize:       mapSize,
		MaxPlayers:    maxPlayers,
		MaxPlayersOff: maxPlayersOff,
		Streams:       streams,
		MarkerOffset:  markerOffset,
		Markers:       markers,
	}, nil
}

func findHeaderValue(data []byte, key string) (int, int, error) {
	keyBytes := []byte(key)
	searchFrom := 0
	for {
		rel := bytes.Index(data[searchFrom:], keyBytes)
		if rel < 0 {
			break
		}
		pos := searchFrom + rel
		if pos >= 4 && pos+len(keyBytes)+4 <= len(data) {
			declaredLen := int(binary.LittleEndian.Uint32(data[pos-4 : pos]))
			value := int(binary.LittleEndian.Uint32(data[pos+len(keyBytes) : pos+len(keyBytes)+4]))
			if declaredLen == len(keyBytes) && value >= 0 && value <= 4096 {
				return value, pos + len(keyBytes), nil
			}
		}
		searchFrom = pos + 1
	}
	return 0, 0, fmt.Errorf("header key %q was not found", key)
}

func findStreams(data []byte) (int, []Stream, error) {
	limit := len(data)
	if limit > 8192 {
		limit = 8192
	}
	for headerSize := 16; headerSize < limit; headerSize++ {
		if data[headerSize] != 0x78 {
			continue
		}
		streams, err := parseStreams(data, headerSize)
		if err == nil && len(streams) == 3 {
			return headerSize, streams, nil
		}
	}
	return 0, nil, errors.New("could not locate the three zlib streams after the map header")
}

func parseStreams(data []byte, offset int) ([]Stream, error) {
	var streams []Stream
	for offset < len(data) {
		stream, err := parseZlibStream(data, offset)
		if err != nil {
			return nil, err
		}
		streams = append(streams, stream)
		offset += stream.CompressedSize
		if len(streams) > 8 {
			return nil, errors.New("too many zlib streams")
		}
	}
	if offset != len(data) {
		return nil, fmt.Errorf("streams end at %d, file size is %d", offset, len(data))
	}
	return streams, nil
}

func parseZlibStream(data []byte, offset int) (Stream, error) {
	if offset+6 > len(data) {
		return Stream{}, errors.New("truncated zlib stream")
	}
	cmf := int(data[offset])
	flg := int(data[offset+1])
	if (cmf*256+flg)%31 != 0 || cmf&0x0f != 8 || flg&0x20 != 0 {
		return Stream{}, fmt.Errorf("bad zlib header at offset %d", offset)
	}

	underlying := bytes.NewReader(data[offset+2:])
	reader := flate.NewReader(underlying)
	out, err := io.ReadAll(reader)
	closeErr := reader.Close()
	if err != nil {
		return Stream{}, err
	}
	if closeErr != nil {
		return Stream{}, closeErr
	}

	deflateConsumed := len(data[offset+2:]) - underlying.Len()
	compressedSize := 2 + deflateConsumed + 4
	if offset+compressedSize > len(data) {
		return Stream{}, errors.New("zlib stream extends beyond end of file")
	}
	storedAdler := binary.BigEndian.Uint32(data[offset+compressedSize-4 : offset+compressedSize])
	if storedAdler != adler32.Checksum(out) {
		return Stream{}, fmt.Errorf("zlib Adler-32 mismatch at offset %d", offset)
	}

	return Stream{
		Offset:         offset,
		CompressedSize: compressedSize,
		Raw:            data[offset : offset+compressedSize],
		Data:           out,
	}, nil
}

func findMarkers(stream []byte, mapSize int) (int, []Marker, error) {
	name := []byte("EstateMarkers")
	namePos := bytes.Index(stream, name)
	if namePos < 0 {
		return 0, nil, errors.New("EstateMarkers block was not found in stream 0")
	}

	bestOffset := -1
	bestScore := -1
	start := namePos + len(name)
	end := start + 128
	if end+markerCount*markerSize > len(stream) {
		end = len(stream) - markerCount*markerSize
	}
	for offset := start; offset <= end; offset++ {
		score := markerPatternScore(stream[offset:offset+markerCount*markerSize], mapSize)
		// The real block is preceded by a 32-record count and ends with a
		// tag-3 sentinel.  This distinguishes it from a shifted window that
		// starts in the zero padding before record 0.
		if offset >= 16 && binary.LittleEndian.Uint32(stream[offset-16:offset-12]) == markerCount {
			score += 10
		}
		last := stream[offset+(markerCount-1)*markerSize : offset+markerCount*markerSize]
		if binary.LittleEndian.Uint32(last[8:12]) == tagSentinel {
			score += 10
		}
		if score > bestScore {
			bestScore = score
			bestOffset = offset
		}
	}
	if bestOffset < 0 || bestScore < 28 {
		return 0, nil, fmt.Errorf("could not confidently locate the 32 EstateMarkers records (best score %d)", bestScore)
	}

	markers := make([]Marker, markerCount)
	for i := 0; i < markerCount; i++ {
		rec := stream[bestOffset+i*markerSize : bestOffset+(i+1)*markerSize]
		markers[i] = Marker{
			Index: i,
			X:     int(rec[1]),
			Y:     int(rec[2]),
			Tag:   int(binary.LittleEndian.Uint32(rec[8:12])),
		}
	}
	if len(startMarkers(markers)) == 0 {
		return 0, nil, errors.New("EstateMarkers block contains no player starts")
	}
	return bestOffset, markers, nil
}

func markerPatternScore(block []byte, mapSize int) int {
	if len(block) < markerCount*markerSize {
		return -1
	}
	score := 0
	for i := 0; i < markerCount-1; i++ {
		rec := block[i*markerSize : (i+1)*markerSize]
		tag := binary.LittleEndian.Uint32(rec[8:12])
		if rec[0] == 0 && rec[3] == 0 && rec[4] == rec[1] &&
			rec[5] == 0 && rec[6] == rec[2] && rec[7] == 0 && tag <= 3 {
			score++
			if mapSize > 0 && int(rec[1]) <= mapSize && int(rec[2]) <= mapSize {
				// Coordinates are in range; the pattern itself is the score.
			}
		}
	}
	return score
}

func startMarkers(markers []Marker) []Marker {
	var starts []Marker
	for _, marker := range markers {
		if marker.Tag == tagStart {
			starts = append(starts, marker)
		}
	}
	return starts
}

func candidateMarkers(markers []Marker) []Marker {
	var candidates []Marker
	for _, marker := range markers {
		if (marker.Tag == tagOther || marker.Tag == tagCapturable) &&
			(marker.X != 0 || marker.Y != 0) {
			candidates = append(candidates, marker)
		}
	}
	return candidates
}

func distance(a, b Marker) float64 {
	dx := float64(a.X - b.X)
	dy := float64(a.Y - b.Y)
	return math.Sqrt(dx*dx + dy*dy)
}

func minDistance(marker Marker, others []Marker) float64 {
	if len(others) == 0 {
		return math.Inf(1)
	}
	min := math.Inf(1)
	for _, other := range others {
		if d := distance(marker, other); d < min {
			min = d
		}
	}
	return min
}

func borderMargin(marker Marker, mapSize int) int {
	margin := marker.X
	if marker.Y < margin {
		margin = marker.Y
	}
	if mapSize > 0 {
		if v := mapSize - 1 - marker.X; v < margin {
			margin = v
		}
		if v := mapSize - 1 - marker.Y; v < margin {
			margin = v
		}
	}
	return margin
}

func tagName(tag int) string {
	switch tag {
	case tagOther:
		return "other/estate"
	case tagCapturable:
		return "capturable"
	case tagStart:
		return "PLAYER START"
	case tagSentinel:
		return "sentinel"
	default:
		return fmt.Sprintf("unknown-%d", tag)
	}
}

func printAnalysis(m *MapFile) {
	starts := startMarkers(m.Markers)
	candidates := candidateMarkers(m.Markers)
	sort.Slice(candidates, func(i, j int) bool {
		return minDistance(candidates[i], starts) > minDistance(candidates[j], starts)
	})

	fmt.Println()
	fmt.Println("Map analysis")
	fmt.Println("------------")
	fmt.Printf("File:          %s\n", m.Path)
	fmt.Printf("Size:          %d bytes\n", len(m.Data))
	fmt.Printf("SHA-256:       %x\n", sha256.Sum256(m.Data))
	fmt.Printf("Header size:   %d bytes\n", m.HeaderSize)
	fmt.Printf("Map size:      %d\n", m.MapSize)
	fmt.Printf("maxplayers:    %d\n", m.MaxPlayers)
	fmt.Printf("Player starts: %d\n", len(starts))
	fmt.Printf("EstateMarkers: stream 0 offset %d\n", m.MarkerOffset)
	for i, stream := range m.Streams {
		fmt.Printf("Stream %d:      offset %d, compressed %d, decompressed %d, sha256 %x\n",
			i, stream.Offset, stream.CompressedSize, len(stream.Data), sha256.Sum256(stream.Data))
	}

	fmt.Println()
	fmt.Println("Markers:")
	fmt.Println(" idx    x    y  tag  meaning          nearest-start  border-margin")
	for _, marker := range m.Markers {
		if marker.Tag == tagSentinel {
			continue
		}
		if marker.X == 0 && marker.Y == 0 && marker.Tag == tagOther {
			continue
		}
		nearest := "-"
		if marker.Tag != tagStart && len(starts) > 0 {
			nearest = fmt.Sprintf("%.1f", minDistance(marker, starts))
		}
		fmt.Printf(" %3d  %3d  %3d  %3d  %-16s %13s  %13d\n",
			marker.Index, marker.X, marker.Y, marker.Tag,
			tagName(marker.Tag), nearest, borderMargin(marker, m.MapSize))
	}

	fmt.Println()
	fmt.Println("Best extra-start candidates by spacing:")
	if len(candidates) == 0 {
		fmt.Println("  none")
	}
	for _, candidate := range candidates {
		fmt.Printf("  marker %d at (%d,%d), tag %d, nearest existing start %.1f, border margin %d\n",
			candidate.Index, candidate.X, candidate.Y, candidate.Tag,
			minDistance(candidate, starts), borderMargin(candidate, m.MapSize))
	}

	fmt.Println()
	fmt.Println("Checks:")
	if m.MaxPlayers == len(starts) {
		fmt.Printf("  OK: maxplayers matches the %d player starts.\n", len(starts))
	} else {
		fmt.Printf("  WARNING: maxplayers is %d but there are %d player starts.\n",
			m.MaxPlayers, len(starts))
	}
	for _, candidate := range candidates {
		d := minDistance(candidate, starts)
		if d < 20 {
			fmt.Printf("  WARNING: marker %d is only %.1f units from an existing start; it may belong to the same estate.\n",
				candidate.Index, d)
		}
		if borderMargin(candidate, m.MapSize) < 5 {
			fmt.Printf("  WARNING: marker %d is very close to the map border (margin %d).\n",
				candidate.Index, borderMargin(candidate, m.MapSize))
		}
	}
	if len(starts)+len(candidates) >= 7 {
		fmt.Println("  OK: enough estate markers exist to customize this map to 7 players.")
	} else {
		fmt.Printf("  WARNING: only %d starts+candidates; 7-player customization may not be possible.\n",
			len(starts)+len(candidates))
	}
}

func chooseAutomatic(m *MapFile, needed int) ([]int, error) {
	starts := startMarkers(m.Markers)
	candidates := candidateMarkers(m.Markers)
	if needed > len(candidates) {
		return nil, fmt.Errorf("need %d extra starts but only %d candidate estate markers exist", needed, len(candidates))
	}

	chosen := make([]Marker, 0, needed)
	used := map[int]bool{}
	for len(chosen) < needed {
		reference := append(append([]Marker{}, starts...), chosen...)
		bestIndex := -1
		bestDistance := -1.0
		bestMargin := -1
		bestTagRank := -1

		for i, candidate := range candidates {
			if used[candidate.Index] {
				continue
			}
			d := minDistance(candidate, reference)
			margin := borderMargin(candidate, m.MapSize)
			tagRank := 0
			if candidate.Tag == tagCapturable {
				tagRank = 1
			}
			better := d > bestDistance+0.001 ||
				(math.Abs(d-bestDistance) <= 0.001 && tagRank > bestTagRank) ||
				(math.Abs(d-bestDistance) <= 0.001 && tagRank == bestTagRank && margin > bestMargin)
			if better {
				bestIndex = i
				bestDistance = d
				bestMargin = margin
				bestTagRank = tagRank
			}
		}
		if bestIndex < 0 {
			return nil, errors.New("no candidate marker could be selected")
		}
		used[candidates[bestIndex].Index] = true
		chosen = append(chosen, candidates[bestIndex])
	}

	result := make([]int, len(chosen))
	for i, marker := range chosen {
		result[i] = marker.Index
	}
	return result, nil
}

func customizeFile(inPath, outPath string, target int, explicit []int, force bool) error {
	if target < 2 || target > 7 {
		return fmt.Errorf("target players must be between 2 and 7, got %d", target)
	}
	absIn, err := filepath.Abs(inPath)
	if err != nil {
		return err
	}
	absOut, err := filepath.Abs(outPath)
	if err != nil {
		return err
	}
	if strings.EqualFold(absIn, absOut) {
		return errors.New("output must be a different file; the original map is never overwritten")
	}
	if _, err := os.Stat(outPath); err == nil && !force {
		return fmt.Errorf("output already exists: %s (use -force to replace it)", outPath)
	}

	m, err := loadMap(inPath)
	if err != nil {
		return err
	}
	starts := startMarkers(m.Markers)
	if target < len(starts) {
		return fmt.Errorf("map already has %d player starts; this tool does not remove starts to reach %d", len(starts), target)
	}
	needed := target - len(starts)

	chosen := explicit
	if len(chosen) == 0 && needed > 0 {
		chosen, err = chooseAutomatic(m, needed)
		if err != nil {
			return err
		}
	}
	if len(chosen) != needed {
		return fmt.Errorf("target %d needs exactly %d extra marker(s), but %d were specified", target, needed, len(chosen))
	}
	for _, index := range chosen {
		if index < 0 || index >= len(m.Markers) {
			return fmt.Errorf("marker index %d is out of range", index)
		}
		marker := m.Markers[index]
		if marker.Tag == tagStart {
			return fmt.Errorf("marker %d is already a player start", index)
		}
		if marker.Tag != tagOther && marker.Tag != tagCapturable {
			return fmt.Errorf("marker %d has tag %d and cannot be converted", index, marker.Tag)
		}
		if marker.X == 0 && marker.Y == 0 {
			return fmt.Errorf("marker %d is empty", index)
		}
	}

	header := append([]byte(nil), m.Header...)
	binary.LittleEndian.PutUint32(header[m.MaxPlayersOff:m.MaxPlayersOff+4], uint32(target))

	stream0 := append([]byte(nil), m.Streams[0].Data...)
	for _, index := range chosen {
		tagOffset := m.MarkerOffset + index*markerSize + 8
		binary.LittleEndian.PutUint32(stream0[tagOffset:tagOffset+4], tagStart)
	}

	var compressed bytes.Buffer
	writer, err := zlib.NewWriterLevel(&compressed, 6)
	if err != nil {
		return err
	}
	if _, err := writer.Write(stream0); err != nil {
		return err
	}
	if err := writer.Close(); err != nil {
		return err
	}

	output := make([]byte, 0, len(header)+compressed.Len()+len(m.Streams[1].Raw)+len(m.Streams[2].Raw))
	output = append(output, header...)
	output = append(output, compressed.Bytes()...)
	output = append(output, m.Streams[1].Raw...)
	output = append(output, m.Streams[2].Raw...)

	verified, err := parseMap(outPath, output)
	if err != nil {
		return fmt.Errorf("internal verification failed: %w", err)
	}
	if verified.MaxPlayers != target || len(startMarkers(verified.Markers)) != target {
		return fmt.Errorf("internal verification failed: maxplayers=%d starts=%d target=%d",
			verified.MaxPlayers, len(startMarkers(verified.Markers)), target)
	}
	if !bytes.Equal(verified.Streams[1].Raw, m.Streams[1].Raw) ||
		!bytes.Equal(verified.Streams[2].Raw, m.Streams[2].Raw) {
		return errors.New("internal verification failed: streams 1 or 2 changed")
	}

	if err := writeFileAtomic(outPath, output, force); err != nil {
		return err
	}

	fmt.Printf("Customized %s -> %s\n", inPath, outPath)
	fmt.Printf("Players: %d -> %d (maxplayers=%d)\n", len(starts), target, target)
	if len(chosen) == 0 {
		fmt.Println("Converted markers: none")
	} else {
		parts := make([]string, len(chosen))
		for i, index := range chosen {
			marker := m.Markers[index]
			parts[i] = fmt.Sprintf("%d at (%d,%d)", index, marker.X, marker.Y)
		}
		fmt.Printf("Converted markers: %s\n", strings.Join(parts, ", "))
	}
	fmt.Printf("Output size: %d bytes\n", len(output))
	fmt.Printf("Output SHA-256: %x\n", sha256.Sum256(output))
	fmt.Println("Verified: output reparses, start count matches, streams 1 and 2 are byte-identical.")
	return nil
}

func writeFileAtomic(path string, data []byte, force bool) error {
	dir := filepath.Dir(path)
	if dir == "" {
		dir = "."
	}
	tmp, err := os.CreateTemp(dir, ".maptool-*.tmp")
	if err != nil {
		return err
	}
	tmpName := tmp.Name()
	defer os.Remove(tmpName)

	if _, err := tmp.Write(data); err != nil {
		tmp.Close()
		return err
	}
	if err := tmp.Close(); err != nil {
		return err
	}
	if force {
		if err := os.Remove(path); err != nil && !errors.Is(err, os.ErrNotExist) {
			return err
		}
	}
	return os.Rename(tmpName, path)
}
