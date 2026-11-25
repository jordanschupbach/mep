-- | DataFrame basics.
module Main (main) where

import qualified Data.Map.Strict as M
import Datamunge
import qualified Datamunge as DM

-- | Twice the input.
twice :: Int -> Int
twice n = n * 2

main :: IO ()
main = do
  frame <- newDataFrame
  selected <- dataFrameSelect frame ["region", "sales"]
  shape <- DM.dataFrameShape selected
  let total = sum shape
      counts = M.fromList [(1 :: Int, "one")]
  print (twice total, M.size counts)
  mapM_ (\row -> print row) shape
  case shape of
    (rows : _) -> print rows
    [] -> putStrLn "empty"
  where
    helper x = x + 1
