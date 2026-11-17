"""Apply the opt-in process-sharding prototype to the pinned KiCad provider."""
import argparse
import hashlib
from pathlib import Path

SOURCE_SHA256 = "38da2a81303970d19948dc985b57bb9885ebcd3004dbdbebc84646577713b8c1"
PROVIDER = "pcbnew/drc/drc_test_provider_creepage.cpp"


def patch(source):
    if hashlib.sha256(source).hexdigest() != SOURCE_SHA256:
        raise ValueError("Expected pristine KiCad 10.0.8 provider; refusing unknown source")
    text = source.decode()

    def replace(old, new):
        nonlocal text
        if text.count(old) != 1:
            raise ValueError("Patch anchor is not unique")
        text = text.replace(old, new)

    replace("#include <common.h>", """#include <common.h>
#include <cstdlib>
#include <charconv>
#include <cstring>
#include <fstream>
#include <iostream>
""")
    replace("    int testCreepage();", """    int testCreepage();
    bool configureShard();
    int m_shardIndex = 0;
    int m_shardCount = 1;
    const char* m_shardReceipt = nullptr;
""")
    replace("bool DRC_TEST_PROVIDER_CREEPAGE::Run()", """bool DRC_TEST_PROVIDER_CREEPAGE::configureShard()
{
    const char* index = std::getenv( "MPS_CREEPAGE_SHARD_INDEX" );
    const char* count = std::getenv( "MPS_CREEPAGE_SHARD_COUNT" );
    m_shardReceipt = std::getenv( "MPS_CREEPAGE_RECEIPT" );
    if( !index && !count && !m_shardReceipt )
        return true;

    auto parse = []( const char* value, int& output )
    {
        if( !value || !*value )
            return false;
        const char* end = value + std::strlen( value );
        auto result = std::from_chars( value, end, output );
        return result.ec == std::errc() && result.ptr == end;
    };
    if( !parse( index, m_shardIndex ) || !parse( count, m_shardCount )
        || m_shardCount < 1 || m_shardCount > 64 || m_shardIndex < 0
        || m_shardIndex >= m_shardCount || !m_shardReceipt || !*m_shardReceipt )
    {
        std::cerr << "Invalid MPS creepage shard configuration\\n";
        return false;
    }
    return true;
}


bool DRC_TEST_PROVIDER_CREEPAGE::Run()""")
    replace("    m_board = m_drcEngine->GetBoard();", """    if( !configureShard() )
        return false;
    m_board = m_drcEngine->GetBoard();""")
    replace("        testCreepage();", """        if( testCreepage() < 0 )
            return false;""")
    replace("    size_t current = 0;", """    size_t current = 0;
    size_t pairOrdinal = 0;
    size_t completedPairs = 0;
    const size_t totalPairs = netcodes.empty() ? 0 : netcodes.size() * ( netcodes.size() - 1 ) / 2;
""")
    replace("""                            if( aNet1 == aNet2 )
                                return;
""", """                            if( aNet1 == aNet2 )
                                return;

                            // Keep ALL layers of a pair together: native item-pair deduplication
                            // spans layers. Geometry, rules and other nets remain unchanged.
                            const size_t ordinal = pairOrdinal++;
                            if( ordinal % m_shardCount != static_cast<size_t>( m_shardIndex ) )
                                return;
                            if( m_drcEngine->IsCancelled() )
                                return;
""")
    replace("""maxConstraint, hasConditional );
                            }
                        } );

    return 1;
}""", """maxConstraint, hasConditional );
                            }
                            if( !m_drcEngine->IsCancelled() )
                                ++completedPairs;
                            if( m_shardReceipt && completedPairs % 16 == 0 )
                                std::cerr << "MPS creepage shard " << m_shardIndex << "/"
                                          << m_shardCount << ": " << completedPairs
                                          << " net pairs completed\\n";
                        } );

    if( m_shardReceipt )
    {
        const size_t expected = totalPairs / m_shardCount
                              + ( static_cast<size_t>( m_shardIndex ) < totalPairs % m_shardCount );
        if( m_drcEngine->IsCancelled() || pairOrdinal != totalPairs || completedPairs != expected
            || m_drcEngine->IsErrorLimitExceeded( DRCE_CREEPAGE ) )
            return -1;
        std::ofstream receipt( m_shardReceipt );
        receipt << "{\\"protocol\\":1,\\"index\\":" << m_shardIndex
                << ",\\"count\\":" << m_shardCount << ",\\"total_pairs\\":" << totalPairs
                << ",\\"completed_pairs\\":" << completedPairs << "}\\n";
        receipt.close();
        if( !receipt )
            return -1;
    }
    return 1;
}""")
    return text.encode()


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("source", type=Path, help="Pristine KiCad 10.0.8 checkout")
    args = ap.parse_args()
    path = args.source / PROVIDER
    path.write_bytes(patch(path.read_bytes()))
    print(path)


if __name__ == "__main__":
    main()
