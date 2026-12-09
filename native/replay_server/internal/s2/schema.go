// Package s2 is the Source 2 schema and value layer of the replay server: flattened
// serializers, classes, field paths and lossless raw-value field decoding. It follows
// github.com/paralin/s2replay (MIT) and keeps every value as its exact wire bits.
package s2

import (
	"strconv"
	"strings"
	"sync"

	"github.com/paralin/s2replay/protocol"
)

// Model is how a field nests in a field path.
type Model uint8

const (
	ModelSimple Model = iota
	ModelFixedArray
	ModelFixedTable
	ModelVariableArray
	ModelVariableTable
)

// TimeKind marks fields whose values are absolute match times or ticks.
type TimeKind uint8

const (
	TimeNone TimeKind = iota
	TimeGameTime
	TimeGameTick
)

// Field is one flattened serializer field.
type Field struct {
	Name           string
	Type           string
	SendNode       string
	SerializerName string
	Encoder        string
	EncodeFlags    int32
	BitCount       int32
	Low, High      float32
	HasFlags       bool
	HasBits        bool
	HasLow         bool
	HasHigh        bool

	BaseType    string
	GenericType string
	Count       int
	Pointer     bool

	Model      Model
	Serializer *Serializer
	// Dec reads simple and fixed-array values; Base reads table presence and array or table
	// lengths; Child reads variable-array elements.
	Dec, Base, Child *Decoder
	// Time is the schema time type of the field's values (elements, for arrays).
	Time TimeKind
}

// Serializer is a flattened serializer: an ordered field list.
type Serializer struct {
	Name    string
	Version int32
	Fields  []*Field
}

// Class is a network class bound to its serializer.
type Class struct {
	ID         int32
	Name       string
	Serializer *Serializer
	mu         sync.Mutex
	paths      map[string]pathResult
}

type pathResult struct {
	path Path
	ok   bool
}

// Schema is everything needed to decode entities: serializers, classes and the class-id width.
type Schema struct {
	Serializers  map[string]*Serializer
	Classes      map[int32]*Class
	ClassesByNam map[string]*Class
	ClassIDBits  int
	MaxClasses   int32
	TickInterval float32
	Fields       []*Field
	Symbols      []string
}

// NewSchema returns an empty schema.
func NewSchema() *Schema {
	return &Schema{
		Serializers:  map[string]*Serializer{},
		Classes:      map[int32]*Class{},
		ClassesByNam: map[string]*Class{},
	}
}

var itemCounts = map[string]int{
	"MAX_ITEM_STOCKS":             8,
	"MAX_ABILITY_DRAFT_ABILITIES": 48,
}

var implicitPointerTypes = map[string]bool{
	"CBodyComponent":    true,
	"CLightComponent":   true,
	"CPhysicsComponent": true,
	"CRenderComponent":  true,
	"CPlayerLocalData":  true,
}

// parseType splits a var type into base type, generic argument, element count and pointer.
func parseType(name string) (base, generic string, count int, pointer bool) {
	name = strings.TrimSpace(name)
	end := len(name)
	if i := strings.IndexByte(name, '<'); i >= 0 {
		end = i
		if j := strings.LastIndexByte(name, '>'); j > i+1 {
			generic = strings.TrimSpace(name[i+1 : j])
		}
	}
	if i := strings.IndexByte(name, '*'); i >= 0 && i < end {
		end = i
		pointer = true
	}
	if i := strings.IndexByte(name, '['); i >= 0 {
		if i < end {
			end = i
		}
		if j := strings.LastIndexByte(name, ']'); j > i+1 {
			c := name[i+1 : j]
			if n, ok := itemCounts[c]; ok {
				count = n
			} else if n, err := strconv.Atoi(c); err == nil && n > 0 {
				count = n
			} else {
				count = 1024
			}
		}
	}
	base = name[:end]
	if implicitPointerTypes[base] {
		pointer = true
	}
	if base == "char" && count == 0 {
		base = "uint8"
	}
	return
}

// ApplySendTables parses DEM_SendTables data: a uvarint length and a CSVCMsg_FlattenedSerializer.
func (s *Schema) ApplySendTables(data []byte) error {
	buf := data
	if n, k := uvarint(data); k > 0 && int(n) <= len(data)-k {
		buf = data[k : k+int(n)]
	}
	flat := &protocol.CSVCMsg_FlattenedSerializer{}
	if err := flat.UnmarshalVT(buf); err != nil {
		flat = &protocol.CSVCMsg_FlattenedSerializer{}
		if err2 := flat.UnmarshalVT(data); err2 != nil {
			return err
		}
	}
	s.Symbols = flat.GetSymbols()
	sym := func(v *int32) string {
		if v == nil || *v < 0 || int(*v) >= len(s.Symbols) {
			return ""
		}
		return s.Symbols[*v]
	}
	fields := map[int32]*Field{}
	for _, raw := range flat.GetSerializers() {
		ser := &Serializer{Name: sym(raw.SerializerNameSym), Version: raw.GetSerializerVersion()}
		for _, i := range raw.GetFieldsIndex() {
			f := fields[i]
			if f == nil {
				if int(i) >= len(flat.GetFields()) {
					continue
				}
				pf := flat.GetFields()[i]
				f = &Field{
					Name:           sym(pf.VarNameSym),
					Type:           sym(pf.VarTypeSym),
					SendNode:       sym(pf.SendNodeSym),
					SerializerName: sym(pf.FieldSerializerNameSym),
					Encoder:        sym(pf.VarEncoderSym),
				}
				if pf.EncodeFlags != nil {
					f.EncodeFlags, f.HasFlags = *pf.EncodeFlags, true
				}
				if pf.BitCount != nil {
					f.BitCount, f.HasBits = *pf.BitCount, true
				}
				if pf.LowValue != nil {
					f.Low, f.HasLow = *pf.LowValue, true
				}
				if pf.HighValue != nil {
					f.High, f.HasHigh = *pf.HighValue, true
				}
				if f.SendNode == "(root)" {
					f.SendNode = ""
				}
				switch f.Name {
				case "m_flSimulationTime", "m_flAnimTime":
					f.Encoder = "simtime"
				case "m_flRuneTime":
					f.Encoder = "runetime"
				}
				f.BaseType, f.GenericType, f.Count, f.Pointer = parseType(f.Type)
				if f.SerializerName != "" {
					f.Serializer = s.Serializers[f.SerializerName]
				}
				f.bind()
				fields[i] = f
				s.Fields = append(s.Fields, f)
			}
			ser.Fields = append(ser.Fields, f)
		}
		s.Serializers[ser.Name] = ser
		if c := s.ClassesByNam[ser.Name]; c != nil {
			c.Serializer, c.paths = ser, nil
		}
	}
	return nil
}

func uvarint(b []byte) (uint64, int) {
	var x uint64
	var s uint
	for i, c := range b {
		if i == 10 {
			return 0, 0
		}
		if c < 0x80 {
			return x | uint64(c)<<s, i + 1
		}
		x |= uint64(c&0x7f) << s
		s += 7
	}
	return 0, 0
}

func (f *Field) bind() {
	timeOf := func(t string) TimeKind {
		switch t {
		case "GameTime_t":
			return TimeGameTime
		case "GameTick_t":
			return TimeGameTick
		}
		return TimeNone
	}
	switch {
	case f.Serializer != nil && f.Pointer:
		f.Model = ModelFixedTable
		f.Base = decBool
	case f.Serializer != nil:
		f.Model = ModelVariableTable
		f.Base = decUvarint32
	case f.BaseType == "CUtlVector" || f.BaseType == "CNetworkUtlVectorBase" || f.BaseType == "CUtlVectorEmbeddedNetworkVar":
		f.Model = ModelVariableArray
		f.Base = decUvarint32
		if f.GenericType != "" {
			base, _, _, _ := parseType(f.GenericType)
			f.Child = f.decoderFor(base)
			f.Time = timeOf(base)
		} else {
			f.Child = decUvarint32
		}
	case f.Count > 0 && f.BaseType != "char":
		f.Model = ModelFixedArray
		f.Dec = f.decoderFor(f.BaseType)
		f.Time = timeOf(f.BaseType)
	default:
		f.Model = ModelSimple
		f.Dec = f.decoderFor(f.BaseType)
		f.Time = timeOf(f.BaseType)
	}
}

func (f *Field) decoderFor(base string) *Decoder {
	if f.Encoder == "fixed8" {
		switch base {
		case "int8", "int16", "int32", "int64":
			return decFixed8S
		}
		return decFixed8
	}
	switch base {
	case "float32":
		return f.floatDecoder()
	case "CNetworkedQuantizedFloat":
		return f.quantizedDecoder()
	case "Vector", "VectorWS":
		return f.vectorDecoder(3)
	case "Vector2D":
		return f.vectorDecoder(2)
	case "Vector4D":
		return f.vectorDecoder(4)
	case "uint64", "CStrongHandle", "HeroFacetKey_t", "ResourceId_t":
		if f.Encoder == "fixed64" {
			return decFixed64
		}
		return decUvarint64
	case "EAbilitySlots_t":
		return decAbilitySlot
	case "bool":
		return decBool
	case "char", "CUtlString", "CUtlSymbolLarge":
		return decString
	case "CUtlBinaryBlock":
		return decBinaryBlock
	case "int8", "int16", "int32", "int64":
		return decVarint32
	case "GameTime_t":
		return decFloat32
	case "QAngle":
		return f.qangleDecoder()
	case "CBodyComponent", "CPhysicsComponent", "CRenderComponent":
		return decComponent
	}
	return decUvarint32
}

func (f *Field) floatDecoder() *Decoder {
	switch f.Encoder {
	case "coord":
		return decCoord
	case "simtime":
		return decSimTime
	case "runetime":
		return decRuneTime
	}
	if !f.HasBits || f.BitCount <= 0 || f.BitCount >= 32 {
		return decFloat32
	}
	return f.quantizedDecoder()
}

func (f *Field) quantizedDecoder() *Decoder {
	if !f.HasBits || f.BitCount == 0 || f.BitCount >= 32 {
		return decFloat32
	}
	low, high := float32(0), float32(1)
	if f.HasLow {
		low = f.Low
	}
	if f.HasHigh {
		high = f.High
	}
	return &Decoder{Kind: DQuantized, Q: NewQuantized(f.BitCount, f.EncodeFlags, low, high)}
}

func (f *Field) vectorDecoder(n int) *Decoder {
	if n == 3 && f.Encoder == "normal" {
		return decNormal3
	}
	return &Decoder{Kind: DVector, N: n, Elem: f.floatDecoder()}
}

func (f *Field) qangleDecoder() *Decoder {
	if f.Encoder == "qangle_pitch_yaw" && f.HasBits {
		return &Decoder{Kind: DQAnglePitchYaw, Bits: int(f.BitCount)}
	}
	if f.Encoder == "qangle_precise" {
		return decQPrecise
	}
	if f.HasBits && f.BitCount != 0 && f.BitCount != 32 {
		return &Decoder{Kind: DQAngleBits, Bits: int(f.BitCount)}
	}
	if f.HasBits && f.BitCount == 32 {
		return decQFloat
	}
	return decQCoord
}

// ApplyServerInfo records the tick interval and the class-id width from max_classes.
func (s *Schema) ApplyServerInfo(msg *protocol.CSVCMsg_ServerInfo) {
	if v := msg.GetTickInterval(); v > 0 {
		s.TickInterval = v
	}
	if n := msg.GetMaxClasses(); n > 0 {
		s.MaxClasses = n
		s.ClassIDBits = bitsFor(n)
	}
}

// ApplyClassInfo binds DEM_ClassInfo classes to serializers.
func (s *Schema) ApplyClassInfo(msg *protocol.CDemoClassInfo) {
	var maxID int32
	for _, raw := range msg.GetClasses() {
		c := &Class{ID: raw.GetClassId(), Name: raw.GetNetworkName(), Serializer: s.Serializers[raw.GetNetworkName()]}
		s.Classes[c.ID] = c
		s.ClassesByNam[c.Name] = c
		if c.ID > maxID {
			maxID = c.ID
		}
	}
	if s.ClassIDBits == 0 {
		s.ClassIDBits = bitsFor(maxID)
	}
}

func bitsFor(n int32) int {
	bits := 0
	for v := n; v > 0; v >>= 1 {
		bits++
	}
	if bits == 0 {
		return 1
	}
	return bits
}
