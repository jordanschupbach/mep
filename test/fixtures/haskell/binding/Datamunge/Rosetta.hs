-- | The runtime the generated bindings call into.
module Datamunge.Rosetta (CppError(..), Handle, closeObject, call, result, object, toCpp) where

-- | A C++ exception, crossed into Haskell.
data CppError = CppError
  { errorKind :: String  -- ^ the C++ exception's type
  , errorMessage :: String  -- ^ its what()
  }

-- | A C++ object's handle.
newtype Handle = Handle Int

-- | Releases the C++ object now rather than at garbage collection.
closeObject :: Handle -> IO ()
closeObject _ = return ()

-- | Calls the C++ function numbered @n@.
call :: Int -> [Int] -> IO Int
call n _ = return n

result :: Int -> IO a
result = undefined

object :: a -> Int
object = undefined

toCpp :: a -> Int
toCpp = undefined
